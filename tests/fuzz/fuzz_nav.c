/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: CHAP, PROT and SEEK.
 *
 * Input: three parts, the bodies of CHAP, PROT and SEEK. They are placed
 * in an otherwise valid file. The reader loads the chapter table and the
 * protection parameters, looks up seek points, and decrypts a packet,
 * all driven by counts and offsets from the input.
 */
#include "fuzz_common.h"
#include "lfac/lfac_protect.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const lfac_key key = {{0}, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}};
    static const uint64_t times[] = {0, 1, 19, 20, 1999, 2000, 2001, 3000, 5999, 6000, 1u << 30};
    fz_part part[3];
    fz_section secs[5];
    fz_file f;
    uint8_t end[30], payload[32] = {0};
    size_t audi_n = 0, i;
    uint8_t *audi = fz_audi(&audi_n);
    lfac_source src;
    lfac_reader *r = NULL;

    if (audi == NULL) {
        return 0;
    }
    fz_split(data, size, part, 3);
    secs[0] = (fz_section){"META", 0, FZ_META, sizeof FZ_META};
    secs[1] = (fz_section){"PROT", 0, part[1].p, part[1].n};
    secs[2] = (fz_section){"CHAP", 0, part[0].p, part[0].n};
    secs[3] = (fz_section){"SEEK", 0, part[2].p, part[2].n};
    secs[4] = (fz_section){"AUDI", 0, audi, audi_n};
    /* Flag bit 0 set, so that a PROT that names a scheme is acted on. */
    if (!fz_build(&f, secs, 5, end, 0, 0x0001, 1, FZ_DURATION_MS)) {
        free(audi);
        return 0;
    }
    f.n -= 16; /* drop the empty FOOT and write one with an end record */
    {
        uint8_t framing[16];
        const uint64_t footer_off = f.n;
        fz_end_record(end, &f, footer_off);
        memcpy(framing, "FOOT", 4);
        lfac_store_le32(framing + 4, 0);
        lfac_store_le64(framing + 8, 30);
        f.p = realloc(f.p, f.n + 16 + 30);
        if (f.p == NULL) {
            free(audi);
            return 0;
        }
        fz_put(&f, framing, 16);
        fz_put(&f, end, 30);
    }
    src = lfac_memory_source(f.p, f.n);
    if (lfac_reader_open(&src, &r) == LFAC_OK) {
        if (lfac_reader_load_chapters(r) == LFAC_OK) {
            for (i = 0; i < lfac_reader_chapter_count(r); i++) {
                const lfac_chapter_rec *c = lfac_reader_chapter(r, i);
                /* Touch every title byte the record claims. */
                size_t k, sum = 0;
                for (k = 0; k < c->title_len; k++) {
                    sum += c->title[k];
                }
                (void)sum;
            }
        }
        if (lfac_reader_load_protection(r) == LFAC_OK) {
            lfac_reader_add_key(r, &key);
            for (i = 0; i < lfac_reader_chapter_count(r); i++) {
                (void)lfac_reader_holds_slot(r, lfac_reader_chapter_slot(r, i));
                (void)lfac_reader_chapter_first_packet(r, i);
            }
            (void)lfac_reader_packet_chapter(r, 150);
            (void)lfac_reader_decrypt_packet(r, 150, payload, sizeof payload);
        }
        for (i = 0; i < sizeof times / sizeof times[0]; i++) {
            lfac_seek_point sp;
            if (lfac_reader_seek(r, times[i], &sp) == LFAC_OK) {
                /* A seek point is a promise that a record can be read
                 * there. Take it up. */
                lfac_packet_iter *it = NULL;
                if (lfac_packet_iter_open(r, sp.record_off, &it) == LFAC_OK) {
                    const uint8_t *p;
                    uint16_t plen;
                    (void)lfac_packet_iter_next(it, &p, &plen);
                    lfac_packet_iter_close(it);
                }
            }
        }
        lfac_reader_close(r);
    }
    free(f.p);
    free(audi);
    return 0;
}
