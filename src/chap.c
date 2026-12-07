/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>
#include <string.h>

#include "le.h"
#include "reader_internal.h"
#include "seek_internal.h"

void lfac_chap_build(const lfac_chapter *chapters, size_t n, uint32_t quantum_ms, lfac_buf *out)
{
    uint8_t rec[LFAC_CHAP_RECORD_FIXED_LEN];
    size_t i;

    lfac_store_le32(rec, (uint32_t)n);
    lfac_buf_put(out, rec, 4);
    for (i = 0; i < n; i++) {
        lfac_store_le64(rec, chapters[i].start_ms);
        /* The seek entry covering the chapter start. Storing it makes a
         * chapter jump one entry read and one ranged read (A.7). */
        lfac_store_le32(rec + 8, (uint32_t)(chapters[i].start_ms / quantum_ms));
        rec[12] = chapters[i].depth;
        rec[13] = 0; /* reserved */
        lfac_store_le16(rec + 14, (uint16_t)chapters[i].title.n);
        lfac_buf_put(out, rec, sizeof rec);
        lfac_buf_put(out, chapters[i].title.p, chapters[i].title.n);
    }
}

lfac_status lfac_reader_load_chapters(lfac_reader *r)
{
    const lfac_section *chap = lfac_reader_find(r, LFAC_SECT_CHAP);
    uint8_t *body;
    lfac_chapter_rec *recs;
    size_t len, o, i;
    uint32_t count;
    lfac_status st;

    if (r->chapters != NULL) {
        return LFAC_OK;
    }
    if (chap->body_len < 4 || chap->body_len > SIZE_MAX) {
        return LFAC_ERR_CHAP;
    }
    len = (size_t)chap->body_len;
    body = malloc(len);
    if (body == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&r->src, chap->body_off, body, len);
    if (st != LFAC_OK) {
        free(body);
        return st;
    }
    count = lfac_load_le32(body);
    /* chapter_count comes from the file. Every record is at least 16
     * bytes, so a count the body cannot hold is refused before it sizes
     * an allocation. */
    if (count == 0 || count > (len - 4) / LFAC_CHAP_RECORD_FIXED_LEN) {
        free(body);
        return LFAC_ERR_CHAP;
    }
    recs = malloc((size_t)count * sizeof *recs);
    if (recs == NULL) {
        free(body);
        return LFAC_ERR_NOMEM;
    }
    o = 4;
    for (i = 0; i < count; i++) {
        size_t title_len;
        if (len - o < LFAC_CHAP_RECORD_FIXED_LEN) {
            goto bad;
        }
        recs[i].start_ms = lfac_load_le64(body + o);
        recs[i].seek_entry = lfac_load_le32(body + o + 8);
        recs[i].depth = body[o + 12];
        title_len = lfac_load_le16(body + o + 14);
        o += LFAC_CHAP_RECORD_FIXED_LEN;
        if (len - o < title_len) {
            goto bad;
        }
        recs[i].title = body + o;
        recs[i].title_len = title_len;
        o += title_len;
    }
    if (o != len) {
        goto bad; /* the records must tile the body exactly */
    }
    r->chap_body = body;
    r->chapters = recs;
    r->chapter_count = count;
    return LFAC_OK;

bad:
    free(recs);
    free(body);
    return LFAC_ERR_CHAP;
}

size_t lfac_reader_chapter_count(const lfac_reader *r)
{
    return r->chapter_count;
}

const lfac_chapter_rec *lfac_reader_chapter(const lfac_reader *r, size_t i)
{
    return i < r->chapter_count ? &r->chapters[i] : NULL;
}
