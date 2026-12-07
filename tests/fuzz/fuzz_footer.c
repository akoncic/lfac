/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: the footer.
 *
 * The input is FOOT's body, placed at the end of an otherwise valid file.
 * The reader walks the TLV records, checks the end record and the footer
 * hash, and reads records 0x01, 0x02 and 0x05. A footer that fails any
 * check must expose no records at all (A.13).
 */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint8_t seek[8 + 12 * 4] = {0xD0, 0x07, 0, 0, 4, 0, 0, 0};
    fz_section secs[5];
    fz_file f;
    size_t audi_n = 0, i;
    uint8_t *audi = fz_audi(&audi_n);
    lfac_source src;
    lfac_reader *r = NULL;
    uint64_t off = 0, ts = 0;

    if (audi == NULL) {
        return 0;
    }
    secs[0] = (fz_section){"META", 0, FZ_META, sizeof FZ_META};
    secs[1] = (fz_section){"PROT", 0, FZ_PROT, sizeof FZ_PROT};
    secs[2] = (fz_section){"CHAP", 0, FZ_CHAP2, sizeof FZ_CHAP2};
    secs[3] = (fz_section){"SEEK", 0, seek, sizeof seek};
    secs[4] = (fz_section){"AUDI", 0, audi, audi_n};
    if (!fz_build(&f, secs, 5, data, size, 0, 1, FZ_DURATION_MS)) {
        free(audi);
        return 0;
    }
    src = lfac_memory_source(f.p, f.n);
    (void)lfac_footer_locate_from_end(&src, &off);
    if (lfac_reader_open(&src, &r) == LFAC_OK) {
        const lfac_status st = lfac_reader_load_footer(r);
        if (st != LFAC_OK && lfac_reader_footer_record_count(r) != 0) {
            abort(); /* a void footer exposed records */
        }
        for (i = 0; i < lfac_reader_footer_record_count(r); i++) {
            const lfac_footer_record *rec = lfac_reader_footer_record(r, i);
            if (rec->body_off > f.n || rec->rlen > f.n - rec->body_off) {
                abort(); /* a record that lies outside the file */
            }
        }
        (void)lfac_reader_total_samples(r, &ts);
        (void)lfac_reader_defects(r);
        lfac_reader_close(r);
    }
    free(f.p);
    free(audi);
    return 0;
}
