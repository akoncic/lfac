/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Chunks: zstd under A.8's frame rules, and the reader's access to the
 * TRSC and SYNC directories and the chunks in CDAT they address.
 */
#define ZSTD_STATIC_LINKING_ONLY /* ZSTD_getFrameHeader: the library is vendored and static */
#include <zstd.h>

#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "crypt.h"
#include "le.h"
#include "lfac/lfac_text.h"
#include "reader_internal.h"

#define WINDOW_LOG_MAX 23 /* 8 MiB (A.8) */

lfac_status lfac_chunk_compress(const uint8_t *raw, size_t raw_len, uint8_t **out,
                                size_t *out_len)
{
    ZSTD_CCtx *cctx;
    uint8_t *dst;
    size_t cap, n;

    if (raw_len > LFAC_CHUNK_LEN_CAP) {
        return LFAC_ERR_REJECTED;
    }
    cctx = ZSTD_createCCtx();
    cap = ZSTD_compressBound(raw_len);
    dst = malloc(cap);
    if (cctx == NULL || dst == NULL) {
        ZSTD_freeCCtx(cctx);
        free(dst);
        return LFAC_ERR_NOMEM;
    }
    /* Level 19 would pick a window above 8 MiB for a large enough input,
     * so the cap is set explicitly. zstd still shrinks it for a small
     * one. */
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 19);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, WINDOW_LOG_MAX);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_contentSizeFlag, 1);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 0);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_dictIDFlag, 0);
    n = ZSTD_compress2(cctx, dst, cap, raw, raw_len);
    ZSTD_freeCCtx(cctx);
    if (ZSTD_isError(n) || n > LFAC_CHUNK_LEN_CAP) {
        free(dst);
        return LFAC_ERR_REJECTED;
    }
    *out = dst;
    *out_len = n;
    return LFAC_OK;
}

lfac_status lfac_chunk_decompress(const uint8_t *comp, size_t comp_len, uint32_t raw_len,
                                  uint8_t **out)
{
    ZSTD_frameHeader fh;
    ZSTD_DCtx *dctx;
    ZSTD_inBuffer in;
    lfac_buf got = {0};
    uint8_t piece[16384];
    lfac_status st = LFAC_ERR_CHUNK_FRAME;
    size_t left = 1;

    /* The frame header is checked before anything is decompressed. */
    if (raw_len > LFAC_CHUNK_LEN_CAP || comp_len > LFAC_CHUNK_LEN_CAP ||
        ZSTD_getFrameHeader(&fh, comp, comp_len) != 0) {
        return LFAC_ERR_CHUNK_FRAME;
    }
    if (fh.frameType != ZSTD_frame ||                 /* not a skippable frame */
        fh.dictID != 0 ||                             /* no dictionary */
        fh.frameContentSize != (unsigned long long)raw_len || /* stated, and equal */
        fh.windowSize > LFAC_CHUNK_WINDOW_CAP) {
        return LFAC_ERR_CHUNK_FRAME;
    }
    dctx = ZSTD_createDCtx();
    if (dctx == NULL) {
        return LFAC_ERR_NOMEM;
    }
    /* The decoder's own limit, so its working memory is bounded whatever
     * the header claims (A.8). */
    ZSTD_DCtx_setParameter(dctx, ZSTD_d_windowLogMax, WINDOW_LOG_MAX);
    in.src = comp;
    in.size = comp_len;
    in.pos = 0;
    while (left != 0) {
        ZSTD_outBuffer o;
        o.dst = piece;
        o.size = sizeof piece;
        o.pos = 0;
        left = ZSTD_decompressStream(dctx, &o, &in);
        if (ZSTD_isError(left) || got.len + o.pos > raw_len) {
            goto done;
        }
        lfac_buf_put(&got, piece, o.pos);
        if (got.failed) {
            st = LFAC_ERR_NOMEM;
            goto done;
        }
        if (left != 0 && in.pos == in.size && o.pos == 0) {
            goto done; /* the frame is cut short */
        }
    }
    /* Exactly one frame: nothing may follow it. */
    if (in.pos != in.size || got.len != raw_len) {
        goto done;
    }
    if (got.p == NULL && (got.p = malloc(1)) == NULL) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    *out = got.p;
    got.p = NULL;
    st = LFAC_OK;
done:
    ZSTD_freeDCtx(dctx);
    lfac_buf_free(&got);
    return st;
}

/* ---- directories --------------------------------------------------------- */

static int known_scheme(uint8_t scheme)
{
    return scheme == 0x01; /* EPUB CFI is the only scheme 1.0 defines (A.9) */
}

static lfac_status read_body(lfac_reader *r, const lfac_section *s, uint8_t **out)
{
    uint8_t *body;
    lfac_status st;

    if (s->body_len > SIZE_MAX - 1) {
        return LFAC_ERR_NOMEM;
    }
    body = malloc((size_t)s->body_len + 1);
    if (body == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&r->src, s->body_off, body, (size_t)s->body_len);
    if (st != LFAC_OK) {
        free(body);
        return st;
    }
    *out = body;
    return LFAC_OK;
}

lfac_status lfac_reader_load_text(lfac_reader *r)
{
    const lfac_section *trsc = lfac_reader_find(r, LFAC_SECT_TRSC);
    const lfac_section *sync = lfac_reader_find(r, LFAC_SECT_SYNC);
    lfac_status st;

    if (r->text_loaded) {
        return LFAC_OK;
    }
    st = lfac_reader_load_chapters(r);
    if (st != LFAC_OK) {
        return st;
    }
    if (trsc != NULL && !trsc->unreadable) {
        uint8_t *body = NULL;
        st = read_body(r, trsc, &body);
        if (st != LFAC_OK) {
            return st;
        }
        /* TRSC-DIR-VALID. On failure the transcript is skipped. */
        if (trsc->body_len >= 8 && lfac_load_le32(body) == r->chapter_count &&
            (body[4] == 0x01 || body[4] == 0x02) &&
            trsc->body_len == 8 + (uint64_t)LFAC_CHUNK_DESC_LEN * r->chapter_count) {
            r->trsc_body = body;
        } else {
            free(body);
            r->defects |= LFAC_DEFECT_TRSC;
        }
    }
    if (sync != NULL && !sync->unreadable) {
        uint8_t *body = NULL;
        lfac_sync_edition *eds = malloc(LFAC_SYNC_MAX_EDITIONS * sizeof *eds);
        size_t n = 0, e;
        int ok;

        if (eds == NULL) {
            return LFAC_ERR_NOMEM;
        }
        st = read_body(r, sync, &body);
        if (st != LFAC_OK) {
            free(eds);
            return st;
        }
        /* SYNC-EDITION-COUNT and SYNC-DESCRIPTOR-WALK. On failure SYNC
         * is skipped. The walk is paid for once, here (A.9). */
        ok = lfac_sync_walk(body, (size_t)sync->body_len, eds, &n) == LFAC_OK;
        for (e = 0; ok && e < n; e++) {
            ok = eds[e].chapter_count == r->chapter_count;
        }
        if (ok) {
            r->sync_body = body;
            r->editions = eds;
            r->edition_count = n;
        } else {
            free(body);
            free(eds);
            r->defects |= LFAC_DEFECT_SYNC;
        }
    }
    r->text_loaded = 1;
    return LFAC_OK;
}

int lfac_reader_transcript(const lfac_reader *r, uint8_t *granularity)
{
    if (r->trsc_body == NULL) {
        return 0;
    }
    *granularity = r->trsc_body[4];
    return 1;
}

size_t lfac_reader_edition_count(const lfac_reader *r)
{
    return r->edition_count;
}

lfac_status lfac_reader_edition(const lfac_reader *r, size_t e, lfac_edition *out)
{
    const lfac_sync_edition *d;

    if (e >= r->edition_count) {
        return LFAC_ERR_RANGE;
    }
    d = &r->editions[e];
    out->locator_scheme = d->locator_scheme;
    out->anchor_granularity = d->anchor_granularity;
    out->edition_id = r->sync_body + d->edition_id_off;
    out->edition_id_len = d->edition_id_len;
    out->content_hash = r->sync_body + d->content_hash_off;
    out->known_scheme = known_scheme(d->locator_scheme);
    return LFAC_OK;
}

/*
 * Fetch and decompress the chunk a 16-byte descriptor addresses. *raw is
 * NULL, with LFAC_OK, for an all-zero descriptor. Readers navigate only
 * through descriptors and assume no ordering or contiguity inside CDAT
 * (A.12), so the one thing checked about placement is that the chunk
 * lies inside CDAT's body.
 */
static lfac_status fetch(lfac_reader *r, const uint8_t *desc, lfac_section_kind owner,
                         unsigned domain, size_t k, uint8_t **raw, uint32_t *raw_len)
{
    const lfac_section *cdat = lfac_reader_find(r, LFAC_SECT_CDAT);
    const lfac_section *sec = lfac_reader_find(r, owner);
    const uint64_t chunk_off = lfac_load_le64(desc);
    const uint32_t comp_len = lfac_load_le32(desc + 8);
    uint8_t *comp;
    size_t slot = 0;
    int encrypted;
    lfac_status st;

    *raw = NULL;
    *raw_len = lfac_load_le32(desc + 12);
    if (chunk_off == 0 && comp_len == 0 && *raw_len == 0) {
        return LFAC_OK;
    }
    if (cdat == NULL || comp_len == 0 || comp_len > LFAC_CHUNK_LEN_CAP ||
        *raw_len > LFAC_CHUNK_LEN_CAP || chunk_off < cdat->body_off ||
        chunk_off - cdat->body_off > cdat->body_len ||
        comp_len > cdat->body_len - (chunk_off - cdat->body_off)) {
        return LFAC_ERR_CHUNK_BOUNDS;
    }
    /* A.8: chunk bodies are ciphertext iff sflags bit 1 is set on the
     * addressing section AND header flag bit 0 is set. Both are tested:
     * testing sflags alone would try to decrypt cleartext. */
    encrypted = (sec->sflags & LFAC_SFLAG_CHUNKS_ENCRYPTED) &&
                (r->header.flags & LFAC_FLAG_ENCRYPTED);
    if (encrypted) {
        /* The key that protects chapter k's audio protects its chunks. */
        st = lfac_reader_load_protection(r);
        if (st != LFAC_OK) {
            return st;
        }
        slot = lfac_reader_chapter_slot(r, k);
        if (!lfac_reader_holds_slot(r, slot)) {
            return LFAC_ERR_NO_KEY;
        }
    }
    comp = malloc(comp_len);
    if (comp == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&r->src, chunk_off, comp, comp_len);
    if (st == LFAC_OK && encrypted) {
        lfac_chunk_xor((lfac_cipher *)r->ciphers + slot, r->header.enc_nonce, domain,
                       (uint32_t)k, 0, comp, comp_len);
    }
    if (st == LFAC_OK) {
        st = lfac_chunk_decompress(comp, comp_len, *raw_len, raw);
    }
    free(comp);
    return st;
}

lfac_status lfac_reader_transcript_chapter(lfac_reader *r, size_t k, int *present,
                                           lfac_transcript *out)
{
    uint8_t *raw = NULL;
    uint32_t raw_len = 0;
    lfac_status st;

    memset(out, 0, sizeof *out);
    *present = 0;
    if (r->trsc_body == NULL || k >= r->chapter_count) {
        return LFAC_ERR_RANGE;
    }
    st = fetch(r, r->trsc_body + 8 + LFAC_CHUNK_DESC_LEN * k, LFAC_SECT_TRSC, 0, k, &raw,
               &raw_len);
    if (st != LFAC_OK || raw == NULL) {
        return st;
    }
    st = lfac_span_stream_decode(raw, raw_len, r->trsc_body[4] == 0x02, out);
    free(raw);
    *present = st == LFAC_OK;
    return st;
}

lfac_status lfac_reader_anchors(lfac_reader *r, size_t e, size_t k, int *present,
                                lfac_anchor_list *out)
{
    uint8_t *raw = NULL;
    uint32_t raw_len = 0;
    lfac_status st;

    memset(out, 0, sizeof *out);
    *present = 0;
    if (e >= r->edition_count || k >= r->chapter_count) {
        return LFAC_ERR_RANGE;
    }
    st = fetch(r, r->sync_body + r->editions[e].chunk_dir_off + LFAC_CHUNK_DESC_LEN * k,
               LFAC_SECT_SYNC, (unsigned)(1 + e), k, &raw, &raw_len);
    if (st != LFAC_OK || raw == NULL) {
        return st;
    }
    st = lfac_anchor_stream_decode(raw, raw_len, out);
    free(raw);
    *present = st == LFAC_OK;
    return st;
}
