/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>
#include <string.h>

#include "reader_internal.h"

lfac_status lfac_reader_open(const lfac_source *src, lfac_reader **out)
{
    uint8_t bytes[LFAC_HEADER_LEN];
    lfac_reader *r;
    lfac_status st;

    *out = NULL;
    /* One 64-byte read gives the whole file geography (A.3). */
    st = lfac_source_read(src, 0, bytes, sizeof bytes);
    if (st != LFAC_OK) {
        return st;
    }
    r = calloc(1, sizeof *r);
    if (r == NULL) {
        return LFAC_ERR_NOMEM;
    }
    r->src = *src;

    st = lfac_header_parse(bytes, &r->header);
    if (st == LFAC_OK) {
        st = lfac_section_walk(r);
    }
    if (st != LFAC_OK) {
        lfac_reader_close(r);
        return st;
    }
    *out = r;
    return LFAC_OK;
}

void lfac_reader_close(lfac_reader *r)
{
    if (r == NULL) {
        return;
    }
    free(r->sections);
    free(r->records);
    free(r->chap_body);
    free(r->chapters);
    free(r->trsc_body);
    free(r->sync_body);
    free(r->editions);
    free(r->prot_body);
    free(r->ciphers);
    free(r->held);
    free(r);
}

const lfac_header *lfac_reader_header(const lfac_reader *r)
{
    return &r->header;
}

size_t lfac_reader_section_count(const lfac_reader *r)
{
    return r->section_count;
}

const lfac_section *lfac_reader_section(const lfac_reader *r, size_t i)
{
    return i < r->section_count ? &r->sections[i] : NULL;
}

const lfac_section *lfac_reader_find(const lfac_reader *r, lfac_section_kind kind)
{
    size_t i;
    if (kind == LFAC_SECT_UNKNOWN) {
        return NULL;
    }
    for (i = 0; i < r->section_count; i++) {
        if (r->sections[i].kind == kind) {
            return &r->sections[i];
        }
    }
    return NULL;
}

unsigned lfac_reader_defects(const lfac_reader *r)
{
    return r->defects;
}
