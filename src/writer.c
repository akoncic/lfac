/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "lfac/lfac_write.h"

#include <string.h>

#include "align.h"
#include "buf.h"
#include "hash.h"
#include "le.h"
#include "reader_internal.h"
#include "seek_internal.h"

#define MAX_WRITE_SECTIONS 8

typedef struct out_section {
    uint8_t tag[4];
    uint32_t sflags;
    lfac_span body;
    uint64_t offset;
    uint64_t framed_len;
    uint64_t hash; /* over the framed extent: framing, body and padding (A.13) */
} out_section;

typedef struct emitter {
    const lfac_sink *sink;
    lfac_xxh64_stream *file_hash;    /* bytes 0 to footer_off - 1 */
    lfac_xxh64_stream *section_hash; /* the section being written */
    int io_failed;
} emitter;

static void emit(emitter *e, const void *p, size_t n)
{
    if (n == 0 || e->io_failed) {
        return;
    }
    if (e->sink->write(e->sink->ctx, p, n) != 0) {
        e->io_failed = 1;
        return;
    }
    lfac_xxh64_stream_update(e->file_hash, p, n);
    lfac_xxh64_stream_update(e->section_hash, p, n);
}

static void put_le16(lfac_buf *b, uint16_t v)
{
    uint8_t t[2];
    lfac_store_le16(t, v);
    lfac_buf_put(b, t, sizeof t);
}

static void put_le32(lfac_buf *b, uint32_t v)
{
    uint8_t t[4];
    lfac_store_le32(t, v);
    lfac_buf_put(b, t, sizeof t);
}

static void put_le64(lfac_buf *b, uint64_t v)
{
    uint8_t t[8];
    lfac_store_le64(t, v);
    lfac_buf_put(b, t, sizeof t);
}

/* A footer record: rtag u8, reserved u8, rlen u32, then the body (A.13). */
static void record_head(lfac_buf *b, uint8_t rtag, uint64_t rlen)
{
    lfac_buf_put_u8(b, rtag);
    lfac_buf_put_u8(b, 0);
    put_le32(b, (uint32_t)rlen);
}

lfac_status lfac_write_canonical(const lfac_write_input *in, const lfac_sink *sink)
{
    out_section secs[MAX_WRITE_SECTIONS];
    size_t nsec = 0, i;
    uint8_t *meta_body = NULL;
    size_t meta_len = 0;
    lfac_buf prot = {0}, foot = {0}, chap = {0}, seek = {0}, trsc = {0}, sync = {0}, cdat = {0};
    uint64_t *placed = NULL; /* chunk_off of [domain][chapter], 0 for none */
    const int has_trsc = in->has_transcript, has_sync = in->n_editions > 0;
    size_t trsc_len = 0, sync_len = 0, d, k;
    lfac_source audi_src;
    lfac_section audi_sec;
    uint64_t n_records = 0;
    lfac_meta meta;
    uint8_t header[LFAC_HEADER_LEN];
    uint64_t off, footer_off, seek_off = 0, payload_off = 0;
    emitter e;
    lfac_status st;
    static const uint8_t zeros[8] = {0};

    memset(&e, 0, sizeof e);
    e.sink = sink;

    /* Refusals come first, so that a rejected input writes nothing. Each
     * footer record's length is a u32 (A.13). */
    if ((in->has_waveform && in->waveform_peaks.n > UINT32_MAX - 6u) ||
        (in->has_cover && in->cover.n > UINT32_MAX) ||
        (in->has_pause_map && in->n_pauses > (UINT32_MAX - 8u) / 8u)) {
        return LFAC_ERR_REJECTED;
    }

    /* ---- section bodies ---- */

    meta = *in->meta;
    meta.present &= ~LFAC_META_COVER_REF;
    if (in->has_cover) {
        /* cover_ref is derived, never given: the art's length, and its
         * xxHash64 in canonical big-endian form, because the field is a
         * byte string and not an integer (A.1, A.5). */
        uint64_t h = lfac_xxh64(in->cover.p, in->cover.n);
        meta.cover_len = in->cover.n;
        for (k = 0; k < 8; k++) {
            meta.cover_hash[k] = (uint8_t)(h >> (8 * (7 - k)));
        }
        meta.present |= LFAC_META_COVER_REF;
    }
    if ((meta.present & LFAC_META_COVER_THUMB) && meta.cover_thumb.n > LFAC_COVER_THUMB_CAP) {
        return LFAC_ERR_REJECTED; /* META-BODY-CAP */
    }
    st = lfac_meta_encode(&meta, &meta_body, &meta_len);
    if (st != LFAC_OK) {
        return st;
    }
    if (meta_len > LFAC_META_BODY_CAP) {
        st = LFAC_ERR_REJECTED; /* META-BODY-CAP */
        goto done;
    }

    /* PROT for the unprotected canonical: scheme 0x00 and zeroed key
     * fields. key_granularity and key_count still declare the slot shape,
     * so the section has the size its protected counterpart needs and the
     * protection pass can fill it in place (A.6). */
    lfac_buf_put_u8(&prot, 0x00);                            /* scheme */
    lfac_buf_put_u8(&prot, in->per_chapter_keys ? 1 : 0);    /* key_granularity */
    put_le16(&prot, 0);                                      /* subsample_enc_len */
    put_le16(&prot, in->key_count);
    put_le16(&prot, 0);                                      /* reserved */
    lfac_buf_zeros(&prot, (size_t)16 * in->key_count);
    if (prot.failed) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }

    /* CHAP and SEEK are derived. SEEK needs the record count and the
     * offset of every decode-start record, which come from walking the
     * length prefixes in AUDI. Records that do not tile are refused. */
    audi_src = lfac_memory_source(in->audi_body.p, in->audi_body.n);
    memset(&audi_sec, 0, sizeof audi_sec);
    audi_sec.body_len = in->audi_body.n;
    st = lfac_audi_walk(&audi_src, &audi_sec, &n_records);
    if (st == LFAC_ERR_AUDI_TILE || st == LFAC_ERR_AUDI_PLEN_ZERO || n_records == 0 ||
        in->n_chapters == 0) {
        st = LFAC_ERR_REJECTED;
    }
    if (st != LFAC_OK) {
        goto done;
    }
    lfac_chap_build(in->chapters, in->n_chapters, in->quantum_ms, &chap);
    st = lfac_seek_build(&audi_src, n_records, in->duration_ms, in->quantum_ms, in->chapters,
                         in->n_chapters, &seek);
    if (st == LFAC_OK && (chap.failed || seek.failed)) {
        st = LFAC_ERR_NOMEM;
    }
    if (st != LFAC_OK) {
        goto done;
    }

    /* ---- TRSC, SYNC and CDAT (A.8, A.9, A.12) ---- */

    /* TRSC and SYNC hold absolute chunk offsets. Those depend on where
     * CDAT lands, which depends on the sizes of TRSC and SYNC, which do
     * not depend on the offsets. So: sizes, then CDAT's place, then the
     * directories. */
    if (in->n_editions > LFAC_SYNC_MAX_EDITIONS) {
        st = LFAC_ERR_REJECTED; /* SYNC-EDITION-COUNT */
        goto done;
    }
    if (has_trsc) {
        trsc_len = 8 + 16 * in->n_chapters;
    }
    if (has_sync) {
        sync_len = 8;
        for (d = 0; d < in->n_editions; d++) {
            if (in->editions[d].edition_id.n > 65535u) {
                st = LFAC_ERR_REJECTED;
                goto done;
            }
            sync_len += 40 + in->editions[d].edition_id.n + 16 * in->n_chapters;
        }
    }
    if (has_trsc || has_sync) {
        const size_t lens[7] = {meta_len, prot.len, chap.len, trsc_len, sync_len, seek.len,
                                in->audi_body.n};
        const int used[7] = {1, 1, 1, has_trsc, has_sync, 1, 1};
        uint64_t cdat_body_off = LFAC_HEADER_LEN;

        for (i = 0; i < 7; i++) {
            if (used[i] &&
                lfac_align8(cdat_body_off + LFAC_FRAMING_LEN + lens[i], &cdat_body_off) != LFAC_OK) {
                st = LFAC_ERR_OVERFLOW;
                goto done;
            }
        }
        cdat_body_off += LFAC_FRAMING_LEN;

        placed = calloc((1 + in->n_editions) * in->n_chapters, sizeof *placed);
        if (placed == NULL) {
            st = LFAC_ERR_NOMEM;
            goto done;
        }
        /* A.12's order: ascending chapter, and within a chapter the
         * transcript chunk, then the sync chunks in edition order. The
         * chunks tile the body: each starts on an 8-byte boundary, the
         * padding is zero, and the body ends where the last chunk ends. */
        for (k = 0; k < in->n_chapters; k++) {
            for (d = 0; d <= in->n_editions; d++) {
                const lfac_chunk *c;
                if (d == 0) {
                    c = has_trsc ? &in->transcript_chunks[k] : NULL;
                } else {
                    c = &in->editions[d - 1].chunks[k];
                }
                if (c == NULL || !c->present) {
                    continue;
                }
                if (c->data.n == 0 || c->data.n > LFAC_CHUNK_LEN_CAP) {
                    st = LFAC_ERR_REJECTED; /* CDAT-CHUNK-LEN */
                    goto done;
                }
                lfac_buf_zeros(&cdat, (size_t)lfac_pad8(cdat.len));
                placed[d * in->n_chapters + k] = cdat_body_off + cdat.len;
                lfac_buf_put(&cdat, c->data.p, c->data.n);
            }
        }

#define DESCRIPTOR(buf, dom, chunk)                                        \
    do {                                                                   \
        const uint64_t at = placed[(dom) * in->n_chapters + k];            \
        put_le64((buf), at);                                               \
        put_le32((buf), at ? (uint32_t)(chunk)->data.n : 0);               \
        put_le32((buf), at ? (chunk)->raw_len : 0);                        \
    } while (0)

        if (has_trsc) {
            put_le32(&trsc, (uint32_t)in->n_chapters);
            lfac_buf_put_u8(&trsc, in->transcript_granularity);
            lfac_buf_zeros(&trsc, 3); /* reserved */
            for (k = 0; k < in->n_chapters; k++) {
                DESCRIPTOR(&trsc, 0, &in->transcript_chunks[k]);
            }
        }
        if (has_sync) {
            put_le16(&sync, (uint16_t)in->n_editions);
            lfac_buf_zeros(&sync, 6); /* reserved */
            for (d = 0; d < in->n_editions; d++) {
                const lfac_edition_input *ed = &in->editions[d];
                /* Packed, with no alignment padding (A.9). */
                lfac_buf_put_u8(&sync, ed->locator_scheme);
                lfac_buf_put_u8(&sync, ed->anchor_granularity);
                put_le16(&sync, (uint16_t)ed->edition_id.n);
                lfac_buf_put(&sync, ed->content_hash, 32);
                lfac_buf_put(&sync, ed->edition_id.p, ed->edition_id.n);
                put_le32(&sync, (uint32_t)in->n_chapters);
                for (k = 0; k < in->n_chapters; k++) {
                    DESCRIPTOR(&sync, d + 1, &ed->chunks[k]);
                }
            }
        }
#undef DESCRIPTOR
        if (trsc.failed || sync.failed || cdat.failed || trsc.len != trsc_len ||
            sync.len != sync_len) {
            st = LFAC_ERR_NOMEM;
            goto done;
        }
    }

#define ADD(t, flags, b_p, b_n)                       \
    do {                                              \
        memcpy(secs[nsec].tag, (t), 4);               \
        secs[nsec].sflags = (flags);                  \
        secs[nsec].body.p = (b_p);                    \
        secs[nsec].body.n = (b_n);                    \
        nsec++;                                       \
    } while (0)

    /* A.2's order. */
    ADD("META", 0, meta_body, meta_len);
    ADD("PROT", 0, prot.p, prot.len);
    ADD("CHAP", 0, chap.p, chap.len);
    if (has_trsc) {
        ADD("TRSC", in->elect_trsc ? LFAC_SFLAG_CHUNKS_ENCRYPTED : 0, trsc.p, trsc.len);
    }
    if (has_sync) {
        ADD("SYNC", in->elect_sync ? LFAC_SFLAG_CHUNKS_ENCRYPTED : 0, sync.p, sync.len);
    }
    ADD("SEEK", 0, seek.p, seek.len);
    ADD("AUDI", 0, in->audi_body.p, in->audi_body.n);
    if (has_trsc || has_sync) {
        ADD("CDAT", 0, cdat.p, cdat.len); /* A.2: present iff TRSC or SYNC is */
    }
#undef ADD

    /* ---- layout ---- */

    off = LFAC_HEADER_LEN; /* first_section_off is 0x40 in version 1.0 (A.3) */
    for (i = 0; i < nsec; i++) {
        uint64_t end;
        secs[i].offset = off;
        if (lfac_align8(off + LFAC_FRAMING_LEN + secs[i].body.n, &end) != LFAC_OK) {
            st = LFAC_ERR_OVERFLOW;
            goto done;
        }
        secs[i].framed_len = end - off;
        if (memcmp(secs[i].tag, "SEEK", 4) == 0) {
            seek_off = off;
        } else if (memcmp(secs[i].tag, "AUDI", 4) == 0) {
            payload_off = off;
        }
        off = end;
    }
    footer_off = off;

    /* HDR-CORE-BOUND: the navigation core fits in the first 2 MiB. A
     * writer refuses, it does not repair. */
    if (payload_off > LFAC_CORE_BOUND) {
        st = LFAC_ERR_REJECTED;
        goto done;
    }

    /* ---- header (A.3) ---- */

    memset(header, 0, sizeof header);
    memcpy(header, "LFAC", 4);
    header[0x04] = LFAC_FORMAT_VERSION_MAJOR;
    header[0x05] = LFAC_FORMAT_VERSION_MINOR;
    /* Bit 0 stays clear: this is the unprotected canonical (A.6). */
    lfac_store_le16(header + 0x06, (uint16_t)((has_trsc ? LFAC_FLAG_TRSC : 0) |
                                              (has_sync ? LFAC_FLAG_SYNC : 0)));
    header[0x08] = 0x01;               /* codec_id: Opus under the Section 3 profile */
    header[0x09] = in->channels;
    lfac_store_le16(header + 0x0A, in->pre_skip);
    lfac_store_le64(header + 0x0C, in->duration_ms);
    lfac_store_le64(header + 0x14, seek_off);
    lfac_store_le64(header + 0x1C, payload_off);
    lfac_store_le64(header + 0x24, footer_off);
    lfac_store_le64(header + 0x2C, LFAC_HEADER_LEN);
    /* enc_nonce at 0x34 stays zero in an unprotected file (A.6). */
    lfac_store_le32(header + 0x3C, lfac_crc32(header, 0x3C));

    /* ---- write the header and sections, hashing as they go ---- */

    e.file_hash = lfac_xxh64_stream_new();
    e.section_hash = lfac_xxh64_stream_new();
    if (e.file_hash == NULL || e.section_hash == NULL) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    emit(&e, header, sizeof header);
    for (i = 0; i < nsec; i++) {
        uint8_t framing[LFAC_FRAMING_LEN];
        lfac_xxh64_stream *fresh = lfac_xxh64_stream_new();

        if (fresh == NULL) {
            st = LFAC_ERR_NOMEM;
            goto done;
        }
        lfac_xxh64_stream_free(e.section_hash);
        e.section_hash = fresh;

        memcpy(framing, secs[i].tag, 4);
        lfac_store_le32(framing + 4, secs[i].sflags);
        lfac_store_le64(framing + 8, secs[i].body.n);
        emit(&e, framing, sizeof framing);
        emit(&e, secs[i].body.p, secs[i].body.n);
        /* Padding is outside body_len and inside every checksum (A.1). */
        emit(&e, zeros, (size_t)lfac_pad8(secs[i].body.n));
        secs[i].hash = lfac_xxh64_stream_digest(e.section_hash);
    }

    /* ---- footer (A.13) ---- */

    /* Records are laid out in ascending rtag order with the end record
     * last. They are computed in dependency order, which is a different
     * thing: everything above is final before record 0x02's values are
     * taken, and the end record's hash is taken last of all. */
    lfac_buf_put(&foot, "FOOT", 4);
    put_le32(&foot, 0);
    put_le64(&foot, 0); /* body_len, set once the records are in */

    record_head(&foot, 0x01, 2u + 20u * nsec);
    put_le16(&foot, (uint16_t)nsec);
    for (i = 0; i < nsec; i++) {
        lfac_buf_put(&foot, secs[i].tag, 4);
        put_le64(&foot, secs[i].offset);
        put_le64(&foot, secs[i].framed_len);
    }

    record_head(&foot, 0x02, 10u + 12u * nsec);
    put_le64(&foot, lfac_xxh64_stream_digest(e.file_hash));
    put_le16(&foot, (uint16_t)nsec);
    for (i = 0; i < nsec; i++) {
        lfac_buf_put(&foot, secs[i].tag, 4);
        put_le64(&foot, secs[i].hash);
    }

    if (in->has_waveform) {
        record_head(&foot, 0x03, 6u + in->waveform_peaks.n);
        put_le16(&foot, in->waveform_interval);
        put_le32(&foot, (uint32_t)in->waveform_peaks.n);
        lfac_buf_put(&foot, in->waveform_peaks.p, in->waveform_peaks.n);
    }
    if (in->has_cover) {
        record_head(&foot, 0x04, in->cover.n);
        lfac_buf_put(&foot, in->cover.p, in->cover.n);
    }
    if (in->has_total_samples) {
        record_head(&foot, 0x05, 8);
        put_le64(&foot, in->total_samples);
    }
    if (in->has_pause_map) {
        record_head(&foot, 0x06, 8u + 8u * (uint64_t)in->n_pauses);
        put_le16(&foot, in->min_pause_ms);
        put_le16(&foot, 0); /* reserved */
        put_le32(&foot, in->n_pauses);
        for (k = 0; k < in->n_pauses; k++) {
            put_le32(&foot, in->pauses[k].start_ms);
            put_le32(&foot, in->pauses[k].dur_ms);
        }
    }
    if (foot.failed) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }

    /* body_len counts the records and the 30-byte end record. FOOT has no
     * padding: the end record is the last bytes of the file, which puts
     * the trailer at EOF-24. */
    lfac_store_le64(foot.p + 8, foot.len - LFAC_FRAMING_LEN + LFAC_FOOT_END_RECORD_LEN);
    {
        /* The footer hash covers FOOT from its framing up to the first
         * byte of the end record. */
        uint64_t footer_hash = lfac_xxh64(foot.p, foot.len);
        record_head(&foot, 0x00, LFAC_FOOT_END_RLEN);
        lfac_buf_put(&foot, "LFACEND.", 8);
        put_le64(&foot, footer_off);
        put_le64(&foot, footer_hash);
    }
    if (foot.failed) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    emit(&e, foot.p, foot.len);
    st = e.io_failed ? LFAC_ERR_IO : LFAC_OK;

done:
    lfac_xxh64_stream_free(e.file_hash);
    lfac_xxh64_stream_free(e.section_hash);
    lfac_buf_free(&prot);
    lfac_buf_free(&foot);
    lfac_buf_free(&chap);
    lfac_buf_free(&seek);
    lfac_buf_free(&trsc);
    lfac_buf_free(&sync);
    lfac_buf_free(&cdat);
    free(placed);
    free(meta_body);
    return st;
}
