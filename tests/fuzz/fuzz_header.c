/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: the fixed header and the section walk.
 *
 * The input is a whole file. Everything that can be reached from the
 * header and the 16-byte framings alone is exercised, and nothing here
 * may read outside the input, whatever the offsets and lengths claim.
 */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    lfac_source src = lfac_memory_source(data, size);
    lfac_reader *r = NULL;
    uint64_t off = 0, n = 0;
    size_t i;

    (void)lfac_footer_locate_from_end(&src, &off);
    if (lfac_reader_open(&src, &r) != LFAC_OK) {
        return 0;
    }
    (void)lfac_reader_header(r);
    (void)lfac_reader_defects(r);
    for (i = 0; i < lfac_reader_section_count(r); i++) {
        const lfac_section *s = lfac_reader_section(r, i);
        (void)lfac_section_kind_of(s->tag);
    }
    /* The record walk is driven by lengths in the file. */
    if (lfac_reader_find(r, LFAC_SECT_AUDI) != NULL) {
        (void)lfac_audi_walk(&src, lfac_reader_find(r, LFAC_SECT_AUDI), &n);
    }
    lfac_reader_close(r);
    return 0;
}
