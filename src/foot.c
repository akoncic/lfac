/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>
#include <string.h>

#include "align.h"
#include "hash.h"
#include "le.h"
#include "reader_internal.h"

static const uint8_t trailer[8] = {'L', 'F', 'A', 'C', 'E', 'N', 'D', '.'};

lfac_status lfac_footer_locate_from_end(const lfac_source *src, uint64_t *footer_off)
{
    uint8_t e[LFAC_FOOT_END_RECORD_LEN];
    uint64_t off;
    lfac_status st;

    if (src->size < LFAC_FOOT_END_RECORD_LEN) {
        return LFAC_ERR_FOOTER_VOID;
    }
    st = lfac_source_read(src, src->size - LFAC_FOOT_END_RECORD_LEN, e, sizeof e);
    if (st != LFAC_OK) {
        return st;
    }
    /* The end record is self-validating: rtag 0, rlen 24, and the ASCII
     * trailer at EOF-24 (A.13). The reserved byte is ignored on read. */
    if (e[0] != 0x00 || lfac_load_le32(e + 2) != LFAC_FOOT_END_RLEN ||
        memcmp(e + 6, trailer, sizeof trailer) != 0) {
        return LFAC_ERR_FOOTER_VOID;
    }
    off = lfac_load_le64(e + 14);
    /* The offset must leave room for FOOT's framing ahead of this record,
     * and sections start on the 8-byte grid. */
    if (!lfac_is_aligned8(off) || off > src->size - LFAC_FOOT_END_RECORD_LEN ||
        src->size - LFAC_FOOT_END_RECORD_LEN - off < LFAC_FRAMING_LEN) {
        return LFAC_ERR_FOOTER_VOID;
    }
    *footer_off = off;
    return LFAC_OK;
}

/* Compare FOOT record 0x01 or 0x02 against the section walk, by tag and,
 * for 0x01, by offset and framed length. Returns 1 if it matches. */
static int table_matches(const lfac_reader *r, const uint8_t *body, uint32_t rlen, int is_table)
{
    size_t head = is_table ? 2u : 10u;
    size_t entry = is_table ? 20u : 12u;
    size_t before_foot = r->section_count - 1;
    size_t count, i;

    if (rlen < head) {
        return 0;
    }
    count = lfac_load_le16(body + head - 2);
    if ((uint64_t)rlen != head + entry * (uint64_t)count || count != before_foot) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const uint8_t *e = body + head + entry * i;
        const lfac_section *s = &r->sections[i];
        if (memcmp(e, s->tag, 4) != 0) {
            return 0;
        }
        if (is_table &&
            (lfac_load_le64(e + 4) != s->offset || lfac_load_le64(e + 12) != s->framed_len)) {
            return 0;
        }
    }
    return 1;
}

lfac_status lfac_reader_load_footer(lfac_reader *r)
{
    const lfac_section *foot = lfac_reader_find(r, LFAC_SECT_FOOT);
    uint8_t *buf = NULL; /* FOOT's framing followed by its body */
    const uint8_t *body;
    lfac_footer_record *recs = NULL;
    size_t nrecs = 0, cap = 0;
    uint64_t len, o;
    unsigned seen_known = 0; /* one bit per rtag 0x00-0x06 */
    int have_table = 0, have_sums = 0, table_ok = 1;
    int found_end = 0;
    lfac_status st = LFAC_ERR_FOOTER_VOID;

    free(r->records);
    r->records = NULL;
    r->record_count = 0;
    r->has_total_samples = 0;
    r->footer_loaded = 1;

    len = foot->body_len;
    if (len < LFAC_FOOT_END_RECORD_LEN || len > SIZE_MAX - LFAC_FRAMING_LEN) {
        return LFAC_ERR_FOOTER_VOID;
    }
    buf = malloc((size_t)len + LFAC_FRAMING_LEN);
    if (buf == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&r->src, foot->offset, buf, (size_t)len + LFAC_FRAMING_LEN);
    if (st != LFAC_OK) {
        goto done;
    }
    body = buf + LFAC_FRAMING_LEN;
    st = LFAC_ERR_FOOTER_VOID;

    /* The TLV records must tile the body exactly and end on the end
     * record (A.13). Nothing is acted on until the whole walk and the
     * hash have passed: a footer that fails either is one whose record
     * boundaries cannot be trusted. */
    o = 0;
    while (o < len) {
        uint8_t rtag;
        uint32_t rlen;

        if (len - o < LFAC_FOOT_RECORD_HEADER_LEN) {
            goto done;
        }
        rtag = body[o];
        rlen = lfac_load_le32(body + o + 2);
        if ((uint64_t)rlen > len - o - LFAC_FOOT_RECORD_HEADER_LEN) {
            goto done;
        }
        if (rtag <= 0x06) {
            /* Each of rtag 0x00-0x06 appears at most once (A.13). */
            if ((seen_known & (1u << rtag)) != 0) {
                goto done;
            }
            seen_known |= 1u << rtag;
        }
        if (nrecs == cap) {
            lfac_footer_record *grown;
            cap = cap ? 2 * cap : 8;
            grown = realloc(recs, cap * sizeof *grown);
            if (grown == NULL) {
                st = LFAC_ERR_NOMEM;
                goto done;
            }
            recs = grown;
        }
        recs[nrecs].rtag = rtag;
        recs[nrecs].rlen = rlen;
        recs[nrecs].body_off = foot->body_off + o + LFAC_FOOT_RECORD_HEADER_LEN;
        nrecs++;

        if (rtag == 0x00) {
            /* The end record: rlen 24, last, ending exactly at body_len. */
            if (rlen != LFAC_FOOT_END_RLEN ||
                o + LFAC_FOOT_END_RECORD_LEN != len) {
                goto done;
            }
            found_end = 1;
            break;
        }
        o += LFAC_FOOT_RECORD_HEADER_LEN + rlen;
    }
    if (!found_end) {
        goto done;
    }

    {
        const uint8_t *end_body = body + o + LFAC_FOOT_RECORD_HEADER_LEN;
        if (memcmp(end_body, trailer, sizeof trailer) != 0 ||
            lfac_load_le64(end_body + 8) != foot->offset) {
            goto done;
        }
        /* The footer hash covers FOOT from its framing up to the first
         * byte of the end record (A.13). */
        if (lfac_xxh64(buf, LFAC_FRAMING_LEN + (size_t)o) != lfac_load_le64(end_body + 16)) {
            goto done;
        }
    }

    /* The footer is sound. Now its records may be read. */
    {
        size_t i;
        for (i = 0; i < nrecs; i++) {
            const uint8_t *rb = body + (recs[i].body_off - foot->body_off);
            switch (recs[i].rtag) {
            case 0x01:
                have_table = 1;
                table_ok = table_ok && table_matches(r, rb, recs[i].rlen, 1);
                break;
            case 0x02:
                have_sums = 1;
                table_ok = table_ok && table_matches(r, rb, recs[i].rlen, 0);
                break;
            case 0x05:
                /* Exact program length. Used only when well-formed. */
                if (recs[i].rlen == 8) {
                    r->has_total_samples = 1;
                    r->total_samples = lfac_load_le64(rb);
                }
                break;
            default:
                /* 0x03, 0x04 and 0x06 are located and left to the caller.
                 * An unrecognized rtag is skipped by its rlen (A.13). */
                break;
            }
        }
    }
    /* Records 0x01 and 0x02 are required and must list the sections the
     * walk found. A mismatch does not void the footer: the walk already
     * succeeded and is the authority. */
    if (!have_table || !have_sums || !table_ok) {
        r->defects |= LFAC_DEFECT_FOOTER_TABLE;
    }

    r->records = recs;
    r->record_count = nrecs;
    recs = NULL;
    st = LFAC_OK;

done:
    free(recs);
    free(buf);
    return st;
}

size_t lfac_reader_footer_record_count(const lfac_reader *r)
{
    return r->record_count;
}

const lfac_footer_record *lfac_reader_footer_record(const lfac_reader *r, size_t i)
{
    return i < r->record_count ? &r->records[i] : NULL;
}

int lfac_reader_total_samples(const lfac_reader *r, uint64_t *out)
{
    if (!r->has_total_samples) {
        return 0;
    }
    *out = r->total_samples;
    return 1;
}
