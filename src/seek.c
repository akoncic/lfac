/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <string.h>

#include "le.h"
#include "reader_internal.h"
#include "seek_internal.h"

/*
 * A.11's formulas, for entry i, with N the record count and k the chapter
 * containing the entry's nominal time:
 *
 *   L(i)         = i x quantum_ms / 20       nominal packet index, need not exist
 *   T(i)         = min(L(i), N - 1)          the packet the entry targets
 *   D(i)         = max(P(k), T(i) - 4)       decode-start record index
 *   pre_roll(i)  = L(i) - D(i)
 *   ts_adjust(i) = D(i) x 20 - i x quantum_ms
 *   pkt_off(i)   = offset of record D(i) from the first byte of AUDI's body
 *
 * D never decreases from one entry to the next, so one forward pass over
 * the records yields every offset.
 */
lfac_status lfac_seek_build(const lfac_source *audi, uint64_t n_records, uint64_t duration_ms,
                            uint32_t quantum_ms, const lfac_chapter *chapters, size_t n_chapters,
                            lfac_buf *out)
{
    const uint64_t count = duration_ms / quantum_ms + 1;
    lfac_audi_cursor cur;
    uint8_t e[LFAC_SEEK_ENTRY_LEN];
    size_t k = 0;
    uint64_t i;
    lfac_status st;

    lfac_store_le32(e, quantum_ms);
    lfac_store_le32(e + 4, (uint32_t)count);
    lfac_buf_put(out, e, LFAC_SEEK_HEAD_LEN);

    st = lfac_audi_cursor_open(&cur, audi, 0, audi->size);
    if (st != LFAC_OK) {
        return st;
    }
    for (i = 0; i < count; i++) {
        const uint64_t nominal_ms = i * quantum_ms;
        /* quantum_ms is a multiple of 20, so this division is exact. */
        const uint64_t nominal = nominal_ms / LFAC_PACKET_MS;
        const uint64_t target = nominal < n_records - 1 ? nominal : n_records - 1;
        uint64_t first_of_chapter, start, pkt_off;

        /* The chapter containing the nominal time is the last one whose
         * start_ms is at or before it. That also covers a nominal time
         * equal to duration_ms. */
        while (k + 1 < n_chapters && chapters[k + 1].start_ms <= nominal_ms) {
            k++;
        }
        first_of_chapter = chapters[k].start_ms / LFAC_PACKET_MS; /* P(k) */
        start = target >= LFAC_NOMINAL_PRE_ROLL ? target - LFAC_NOMINAL_PRE_ROLL : 0;
        if (start < first_of_chapter) {
            /* An entry's decode-start packet must not precede the first
             * packet of its chapter. P(0) is 0, so this is also the clamp
             * at packet 0. */
            start = first_of_chapter;
        }
        st = lfac_audi_cursor_to(&cur, start, &pkt_off);
        if (st != LFAC_OK) {
            break;
        }
        lfac_store_le64(e, pkt_off);
        /* pre_roll is measured from L and not from T. At the final entry,
         * when the quantum divides the duration, L is N and T is N - 1:
         * that entry alone carries pre_roll 5 and ts_adjust_ms -100, and
         * ts_adjust_ms stays equal to -20 x pre_roll. */
        lfac_store_le16(e + 8, (uint16_t)(int16_t)((int64_t)(start * LFAC_PACKET_MS) -
                                                   (int64_t)nominal_ms));
        e[10] = (uint8_t)(nominal - start);
        e[11] = 0; /* reserved */
        lfac_buf_put(out, e, sizeof e);
    }
    lfac_audi_cursor_close(&cur);
    return st;
}

static lfac_status load_seek_head(lfac_reader *r)
{
    const lfac_section *seek = lfac_reader_find(r, LFAC_SECT_SEEK);
    uint8_t h[LFAC_SEEK_HEAD_LEN];
    lfac_status st;

    if (r->seek_head_loaded) {
        return LFAC_OK;
    }
    if (seek->body_len < LFAC_SEEK_HEAD_LEN) {
        return LFAC_ERR_SEEK;
    }
    st = lfac_source_read(&r->src, seek->body_off, h, sizeof h);
    if (st != LFAC_OK) {
        return st;
    }
    r->quantum_ms = lfac_load_le32(h);
    r->entry_count = lfac_load_le32(h + 4);
    /* A quantum of 0 would divide by zero below, and one off the 20 ms
     * lattice would put nominal times between packets (A.11). */
    if (r->quantum_ms < LFAC_PACKET_MS || r->quantum_ms % LFAC_PACKET_MS != 0) {
        return LFAC_ERR_SEEK;
    }
    if (seek->body_len != LFAC_SEEK_HEAD_LEN + LFAC_SEEK_ENTRY_LEN * (uint64_t)r->entry_count ||
        r->entry_count != r->header.duration_ms / r->quantum_ms + 1) {
        return LFAC_ERR_SEEK;
    }
    r->seek_head_loaded = 1;
    return LFAC_OK;
}

lfac_status lfac_reader_seek(lfac_reader *r, uint64_t t_ms, lfac_seek_point *out)
{
    const lfac_section *seek = lfac_reader_find(r, LFAC_SECT_SEEK);
    const lfac_section *audi = lfac_reader_find(r, LFAC_SECT_AUDI);
    uint8_t e[LFAC_SEEK_ENTRY_LEN];
    uint64_t i, pkt_off;
    int64_t start_ms;
    lfac_status st;

    if (t_ms >= r->header.duration_ms) {
        return LFAC_ERR_RANGE;
    }
    st = load_seek_head(r);
    if (st != LFAC_OK) {
        return st;
    }
    /* Fixed-width entries make the lookup a pure index computation: one
     * 12-byte read (A.11). */
    i = t_ms / r->quantum_ms; /* below entry_count, because t is below duration_ms */
    st = lfac_source_read(&r->src,
                          seek->body_off + LFAC_SEEK_HEAD_LEN + LFAC_SEEK_ENTRY_LEN * i, e,
                          sizeof e);
    if (st != LFAC_OK) {
        return st;
    }
    pkt_off = lfac_load_le64(e);
    /* ts_adjust_ms is signed. The decode-start timestamp it gives must be
     * a real packet time: not negative, on the lattice, and not after the
     * time asked for. */
    start_ms = (int64_t)(i * r->quantum_ms) + (int16_t)lfac_load_le16(e + 8);
    if (start_ms < 0 || start_ms % LFAC_PACKET_MS != 0 || (uint64_t)start_ms > t_ms ||
        pkt_off >= audi->body_len) {
        return LFAC_ERR_SEEK;
    }
    /* pkt_off is relative to AUDI's body, which is what lets the index
     * survive the protection pass unchanged (A.1, A.11). */
    out->record_off = audi->body_off + pkt_off;
    out->decode_start_ms = (uint64_t)start_ms;
    out->sequence = (uint64_t)start_ms / LFAC_PACKET_MS; /* exact on the lattice (A.10) */
    out->pre_roll = e[10];
    out->entry = (uint32_t)i;
    out->quantum_ms = r->quantum_ms;
    return LFAC_OK;
}
