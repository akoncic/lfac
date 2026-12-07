/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: the TRSC and SYNC directories, and the chunks they point
 * at.
 *
 * Input: three parts, the bodies of TRSC, SYNC and CDAT. SYNC is also
 * walked directly, since its descriptors are packed and their sizes come
 * from the file (A.9). Every descriptor the directories hold is followed,
 * which runs the bounds check on chunk_off and comp_len and then zstd.
 */
#include "fuzz_common.h"
#include "lfac/lfac_text.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static lfac_sync_edition eds[LFAC_SYNC_MAX_EDITIONS];
    static const uint8_t seek[8 + 12 * 4] = {0xD0, 0x07, 0, 0, 4, 0, 0, 0};
    fz_part part[3];
    fz_section secs[8];
    fz_file f;
    size_t audi_n = 0, n_eds = 0, e, k;
    uint8_t *audi = fz_audi(&audi_n);
    lfac_source src;
    lfac_reader *r = NULL;

    if (audi == NULL) {
        return 0;
    }
    fz_split(data, size, part, 3);
    (void)lfac_sync_walk(part[1].p, part[1].n, eds, &n_eds);

    secs[0] = (fz_section){"META", 0, FZ_META, sizeof FZ_META};
    secs[1] = (fz_section){"PROT", 0, FZ_PROT, sizeof FZ_PROT};
    secs[2] = (fz_section){"CHAP", 0, FZ_CHAP2, sizeof FZ_CHAP2};
    secs[3] = (fz_section){"TRSC", 0, part[0].p, part[0].n};
    secs[4] = (fz_section){"SYNC", 0, part[1].p, part[1].n};
    secs[5] = (fz_section){"SEEK", 0, seek, sizeof seek};
    secs[6] = (fz_section){"AUDI", 0, audi, audi_n};
    secs[7] = (fz_section){"CDAT", 0, part[2].p, part[2].n};
    if (!fz_build(&f, secs, 8, NULL, 0, 0x000A, 1, FZ_DURATION_MS)) {
        free(audi);
        return 0;
    }
    src = lfac_memory_source(f.p, f.n);
    if (lfac_reader_open(&src, &r) == LFAC_OK) {
        if (lfac_reader_load_text(r) == LFAC_OK) {
            uint8_t gran = 0;
            const int has = lfac_reader_transcript(r, &gran);
            for (k = 0; k < lfac_reader_chapter_count(r); k++) {
                lfac_transcript t;
                int present = 0;
                if (has) {
                    (void)lfac_reader_transcript_chapter(r, k, &present, &t);
                    lfac_transcript_free(&t);
                }
                for (e = 0; e < lfac_reader_edition_count(r); e++) {
                    lfac_anchor_list a;
                    lfac_edition ed;
                    (void)lfac_reader_edition(r, e, &ed);
                    (void)lfac_reader_anchors(r, e, k, &present, &a);
                    lfac_anchor_list_free(&a);
                }
            }
        }
        lfac_reader_close(r);
    }
    free(f.p);
    free(audi);
    return 0;
}
