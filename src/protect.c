/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * The protection pass (A.6) and the reader's keys.
 *
 * Protecting and unprotecting share one body. CTR is its own inverse, so
 * the same XOR over the same byte ranges serves both. What differs is
 * which way the header and PROT fields are set, and where the keys and
 * nonce come from.
 */
#include "lfac/lfac_protect.h"

#include <stdlib.h>
#include <string.h>

#include "crypt.h"
#include "hash.h"
#include "le.h"
#include "lfac/lfac_text.h"
#include "reader_internal.h"

#define PROT_HEAD_LEN 8u
#define WINDOW (1u << 20)

/* ---- the reader's keys --------------------------------------------------- */

lfac_status lfac_reader_load_protection(lfac_reader *r)
{
    const lfac_section *s = lfac_reader_find(r, LFAC_SECT_PROT);
    uint8_t *body;
    lfac_status st;

    if (r->prot_body != NULL) {
        return LFAC_OK;
    }
    st = lfac_reader_load_chapters(r);
    if (st != LFAC_OK) {
        return st;
    }
    if (s->body_len < PROT_HEAD_LEN || s->body_len > PROT_HEAD_LEN + 16u * 65535u) {
        return LFAC_ERR_PROT;
    }
    body = malloc((size_t)s->body_len);
    if (body == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&r->src, s->body_off, body, (size_t)s->body_len);
    if (st != LFAC_OK) {
        free(body);
        return st;
    }
    r->prot.scheme = body[0];
    r->prot.key_granularity = body[1];
    r->prot.subsample_enc_len = lfac_load_le16(body + 2);
    r->prot.key_count = lfac_load_le16(body + 4);
    r->prot.key_ids = body + PROT_HEAD_LEN;
    /* PROT-FIELDS-VALID and PROT-KEYCOUNT, as far as decryption depends
     * on them. */
    if (r->prot.scheme > LFAC_SCHEME_SUBSAMPLE || r->prot.key_granularity > 1 ||
        s->body_len != PROT_HEAD_LEN + 16u * (uint64_t)r->prot.key_count ||
        (r->prot.key_granularity == 0 ? r->prot.key_count != 1
                                      : r->prot.key_count != r->chapter_count) ||
        (r->prot.scheme == LFAC_SCHEME_SUBSAMPLE && r->prot.subsample_enc_len < 16)) {
        free(body);
        return LFAC_ERR_PROT;
    }
    r->ciphers = calloc(r->prot.key_count, sizeof(lfac_cipher));
    r->held = calloc(r->prot.key_count, 1);
    if (r->ciphers == NULL || r->held == NULL) {
        free(body);
        free(r->ciphers);
        free(r->held);
        r->ciphers = NULL;
        r->held = NULL;
        return LFAC_ERR_NOMEM;
    }
    r->prot_body = body;
    return LFAC_OK;
}

const lfac_protection *lfac_reader_protection(const lfac_reader *r)
{
    return r->prot_body != NULL ? &r->prot : NULL;
}

void lfac_reader_add_key(lfac_reader *r, const lfac_key *key)
{
    size_t i;

    if (r->prot_body == NULL) {
        return;
    }
    for (i = 0; i < r->prot.key_count; i++) {
        if (memcmp(r->prot.key_ids + 16 * i, key->key_id, 16) == 0) {
            lfac_cipher_init((lfac_cipher *)r->ciphers + i, key->key);
            r->held[i] = 1;
        }
    }
}

size_t lfac_reader_chapter_slot(const lfac_reader *r, size_t k)
{
    return r->prot.key_granularity == 1 ? k : 0;
}

int lfac_reader_holds_slot(const lfac_reader *r, size_t slot)
{
    return r->held != NULL && slot < r->prot.key_count && r->held[slot];
}

uint64_t lfac_reader_chapter_first_packet(const lfac_reader *r, size_t k)
{
    return r->chapters[k].start_ms / LFAC_PACKET_MS;
}

size_t lfac_reader_packet_chapter(const lfac_reader *r, uint64_t s)
{
    /* Records are ordered by start_ms (A.7), so P is non-decreasing. Where
     * several chapters share a first packet the last of them owns it: the
     * others have empty spans. */
    size_t lo = 0, hi = r->chapter_count;
    while (hi - lo > 1) {
        const size_t mid = lo + (hi - lo) / 2;
        if (r->chapters[mid].start_ms / LFAC_PACKET_MS <= s) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

lfac_status lfac_reader_decrypt_packet(lfac_reader *r, uint64_t s, uint8_t *payload,
                                       size_t plen)
{
    size_t slot, n = plen;

    if (r->prot_body == NULL) {
        return LFAC_ERR_PROT;
    }
    /* A.6: scheme is 0x00 iff header flag bit 0 is clear. A file where the
     * two disagree is not decrypted on the strength of either alone. */
    if (!(r->header.flags & LFAC_FLAG_ENCRYPTED) || r->prot.scheme == LFAC_SCHEME_NONE) {
        return LFAC_OK;
    }
    slot = lfac_reader_chapter_slot(r, lfac_reader_packet_chapter(r, s));
    if (!r->held[slot]) {
        return LFAC_ERR_NO_KEY;
    }
    /* Scheme 0x02 covers the first min(plen, subsample_enc_len) bytes. */
    if (r->prot.scheme == LFAC_SCHEME_SUBSAMPLE && n > r->prot.subsample_enc_len) {
        n = r->prot.subsample_enc_len;
    }
    lfac_ctr_xor((lfac_cipher *)r->ciphers + slot, r->header.enc_nonce, s, 0, payload, n);
    return LFAC_OK;
}

/* ---- the pass ------------------------------------------------------------ */

typedef struct pass {
    const lfac_rw *f;
    lfac_reader *r;
    lfac_cipher *ciphers; /* one per key slot */
    uint8_t nonce[8];
    uint8_t scheme;
    uint16_t subsample;
    int per_chapter;
} pass;

static lfac_status put(const lfac_rw *f, uint64_t off, const void *p, size_t n)
{
    return f->write(f->src.ctx, off, p, n) == 0 ? LFAC_OK : LFAC_ERR_IO;
}

/* Step 4: every AUDI payload, under the key of the chapter whose packet
 * span it falls in. Length prefixes are never touched. */
static lfac_status crypt_audi(pass *p)
{
    const lfac_section *audi = lfac_reader_find(p->r, LFAC_SECT_AUDI);
    uint8_t *win = malloc(WINDOW);
    uint64_t o = 0, s = 0;
    size_t k = 0;
    lfac_status st = LFAC_OK;

    if (win == NULL) {
        return LFAC_ERR_NOMEM;
    }
    while (o < audi->body_len && st == LFAC_OK) {
        const uint64_t left = audi->body_len - o;
        const size_t n = left < WINDOW ? (size_t)left : WINDOW;
        size_t at = 0;

        st = lfac_source_read(&p->f->src, audi->body_off + o, win, n);
        /* Whole records only: one that does not fit starts the next
         * window. A record is at most 65 537 bytes, so progress is sure. */
        while (st == LFAC_OK && n - at >= 2) {
            const size_t plen = lfac_load_le16(win + at);
            size_t enc = plen;

            if (plen == 0) {
                st = LFAC_ERR_AUDI_PLEN_ZERO;
                break;
            }
            if (plen > n - at - 2) {
                if (at == 0) {
                    st = LFAC_ERR_AUDI_TILE; /* runs past the body */
                }
                break;
            }
            /* A.6: the key is re-selected at every P(k). */
            while (k + 1 < p->r->chapter_count &&
                   p->r->chapters[k + 1].start_ms / LFAC_PACKET_MS <= s) {
                k++;
            }
            if (p->scheme == LFAC_SCHEME_SUBSAMPLE && enc > p->subsample) {
                enc = p->subsample;
            }
            lfac_ctr_xor(&p->ciphers[p->per_chapter ? k : 0], p->nonce, s, 0, win + at + 2, enc);
            at += 2 + plen;
            s++;
        }
        if (st == LFAC_OK && at == 0) {
            st = LFAC_ERR_AUDI_TILE; /* a lone trailing byte */
        }
        if (st == LFAC_OK) {
            st = put(p->f, audi->body_off + o, win, at);
            o += at;
        }
    }
    free(win);
    return st;
}

/*
 * Step 5: for each elected section, exactly comp_len bytes at each
 * descriptor's chunk_off. With check set nothing is written: the pass
 * only asks whether any chunk would come out starting with the zstd
 * magic, which CHUNK-ENC-CONJUNCTION reads as cleartext.
 */
static lfac_status crypt_chunks(pass *p, int check)
{
    const lfac_section *cdat = lfac_reader_find(p->r, LFAC_SECT_CDAT);
    const lfac_section *trsc = lfac_reader_find(p->r, LFAC_SECT_TRSC);
    const lfac_section *sync = lfac_reader_find(p->r, LFAC_SECT_SYNC);
    static const uint8_t magic[4] = {0x28, 0xB5, 0x2F, 0xFD};
    uint8_t *buf = malloc(WINDOW);
    lfac_status st = LFAC_OK;
    size_t d, k;

    if (buf == NULL) {
        return LFAC_ERR_NOMEM;
    }
    for (d = 0; d <= p->r->edition_count && st == LFAC_OK; d++) {
        const lfac_section *owner = d == 0 ? trsc : sync;
        const uint8_t *dir;

        if (d == 0 && p->r->trsc_body == NULL) {
            continue;
        }
        if (!(owner->sflags & LFAC_SFLAG_CHUNKS_ENCRYPTED)) {
            continue;
        }
        dir = d == 0 ? p->r->trsc_body + 8
                     : p->r->sync_body + p->r->editions[d - 1].chunk_dir_off;
        for (k = 0; k < p->r->chapter_count && st == LFAC_OK; k++) {
            const uint64_t off = lfac_load_le64(dir + 16 * k);
            const uint32_t comp_len = lfac_load_le32(dir + 16 * k + 8);
            lfac_cipher *c = &p->ciphers[p->per_chapter ? k : 0];
            uint64_t done = 0;

            if (off == 0 && comp_len == 0) {
                continue;
            }
            if (cdat == NULL || comp_len > LFAC_CHUNK_LEN_CAP || off < cdat->body_off ||
                off - cdat->body_off > cdat->body_len ||
                comp_len > cdat->body_len - (off - cdat->body_off)) {
                st = LFAC_ERR_CHUNK_BOUNDS;
                break;
            }
            while (done < comp_len && st == LFAC_OK) {
                const size_t n = comp_len - done < WINDOW ? (size_t)(comp_len - done) : WINDOW;
                st = lfac_source_read(&p->f->src, off + done, buf, check && n > 4 ? 4 : n);
                if (st != LFAC_OK) {
                    break;
                }
                lfac_chunk_xor(c, p->nonce, (unsigned)d, (uint32_t)k, done, buf,
                               check && n > 4 ? 4 : n);
                if (check) {
                    if (comp_len >= 4 && memcmp(buf, magic, 4) == 0) {
                        st = LFAC_ERR_REJECTED;
                    }
                    break;
                }
                st = put(p->f, off + done, buf, n);
                done += n;
            }
        }
    }
    free(buf);
    return st;
}

/* Steps 6 and 7: FOOT record 0x02, then the footer hash, which covers it
 * and so comes last of all. */
static lfac_status rewrite_checksums(pass *p)
{
    const lfac_header *h = &p->r->header;
    const lfac_footer_record *rec = NULL;
    uint8_t *body;
    uint8_t le[8];
    uint64_t hash;
    size_t i, n = 0;
    lfac_status st;

    for (i = 0; i < p->r->record_count; i++) {
        if (p->r->records[i].rtag == 0x02) {
            rec = &p->r->records[i];
        }
    }
    for (i = 0; i < p->r->section_count; i++) {
        n += p->r->sections[i].kind != LFAC_SECT_FOOT;
    }
    if (rec == NULL || rec->rlen != 10 + 12 * n) {
        return LFAC_ERR_REJECTED;
    }
    body = malloc(rec->rlen);
    if (body == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_xxh64_source(&p->f->src, 0, h->footer_off, &hash);
    lfac_store_le64(body, hash);
    lfac_store_le16(body + 8, (uint16_t)n);
    for (i = 0, n = 0; i < p->r->section_count && st == LFAC_OK; i++) {
        const lfac_section *s = &p->r->sections[i];
        if (s->kind == LFAC_SECT_FOOT) {
            continue;
        }
        /* Every section is hashed again. Only PROT, AUDI and CDAT can
         * have changed, and the others come out as they were. */
        st = lfac_xxh64_source(&p->f->src, s->offset, s->framed_len, &hash);
        memcpy(body + 10 + 12 * n, s->tag, 4);
        lfac_store_le64(body + 10 + 12 * n + 4, hash);
        n++;
    }
    if (st == LFAC_OK) {
        st = put(p->f, rec->body_off, body, rec->rlen);
    }
    free(body);
    if (st != LFAC_OK) {
        return st;
    }
    /* From FOOT's framing up to the first byte of the end record. */
    st = lfac_xxh64_source(&p->f->src, h->footer_off,
                           p->f->src.size - LFAC_FOOT_END_RECORD_LEN - h->footer_off, &hash);
    if (st != LFAC_OK) {
        return st;
    }
    lfac_store_le64(le, hash);
    return put(p->f, p->f->src.size - 8, le, 8);
}

/* Steps 1 to 3: the header and PROT. */
static lfac_status rewrite_head(pass *p, int protect, const lfac_key *keys)
{
    const lfac_section *prot = lfac_reader_find(p->r, LFAC_SECT_PROT);
    uint8_t header[LFAC_HEADER_LEN];
    uint8_t *body;
    const size_t n = (size_t)prot->body_len;
    size_t i;
    lfac_status st = lfac_source_read(&p->f->src, 0, header, sizeof header);

    if (st != LFAC_OK) {
        return st;
    }
    body = malloc(n);
    if (body == NULL) {
        return LFAC_ERR_NOMEM;
    }
    st = lfac_source_read(&p->f->src, prot->body_off, body, n);
    if (st == LFAC_OK) {
        uint16_t flags = lfac_load_le16(header + 0x06);
        /* Step 1: flag bit 0 and enc_nonce. */
        flags = protect ? (uint16_t)(flags | LFAC_FLAG_ENCRYPTED)
                        : (uint16_t)(flags & ~LFAC_FLAG_ENCRYPTED);
        lfac_store_le16(header + 0x06, flags);
        memset(header + 0x34, 0, 8);
        if (protect) {
            memcpy(header + 0x34, p->nonce, 8);
        }
        /* Step 2: scheme, subsample_enc_len and every key ID.
         * key_granularity and key_count are not touched. */
        body[0] = protect ? p->scheme : LFAC_SCHEME_NONE;
        lfac_store_le16(body + 2, protect ? p->subsample : 0);
        for (i = 0; i < p->r->prot.key_count; i++) {
            if (protect) {
                memcpy(body + PROT_HEAD_LEN + 16 * i, keys[i].key_id, 16);
            } else {
                memset(body + PROT_HEAD_LEN + 16 * i, 0, 16);
            }
        }
        /* Step 3: the CRC, over bytes 0x00 to 0x3B. */
        lfac_store_le32(header + 0x3C, lfac_crc32(header, 0x3C));
        st = put(p->f, 0, header, sizeof header);
    }
    if (st == LFAC_OK) {
        st = put(p->f, prot->body_off, body, n);
    }
    free(body);
    return st;
}

/* Open the file and load everything the pass reads: the footer, the
 * chapters, PROT, and the chunk directories. */
static lfac_status open_for_pass(const lfac_rw *f, lfac_reader **out)
{
    lfac_reader *r = NULL;
    lfac_status st = lfac_reader_open(&f->src, &r);

    if (st == LFAC_OK) {
        st = lfac_reader_load_footer(r);
    }
    if (st == LFAC_OK) {
        st = lfac_reader_load_protection(r);
    }
    if (st == LFAC_OK) {
        st = lfac_reader_load_text(r);
    }
    /* A file whose footer table or chunk directories are unsound cannot
     * be kept consistent by a pass that rewrites checksums and encrypts
     * by descriptor. */
    if (st == LFAC_OK && (lfac_reader_defects(r) & (LFAC_DEFECT_FOOTER_TABLE | LFAC_DEFECT_TRSC |
                                                    LFAC_DEFECT_SYNC))) {
        st = LFAC_ERR_REJECTED;
    }
    if (st != LFAC_OK) {
        lfac_reader_close(r);
        return st == LFAC_ERR_FOOTER_VOID || st == LFAC_ERR_PROT ? LFAC_ERR_REJECTED : st;
    }
    *out = r;
    return LFAC_OK;
}

lfac_status lfac_protect(const lfac_rw *f, const lfac_protect_params *params)
{
    pass p;
    size_t i;
    lfac_status st;

    memset(&p, 0, sizeof p);
    st = open_for_pass(f, &p.r);
    if (st != LFAC_OK) {
        return st;
    }
    p.f = f;
    p.scheme = params->scheme;
    p.subsample = params->scheme == LFAC_SCHEME_SUBSAMPLE ? params->subsample_enc_len : 0;
    p.per_chapter = p.r->prot.key_granularity == 1;
    memcpy(p.nonce, params->nonce, 8);

    if ((p.r->header.flags & LFAC_FLAG_ENCRYPTED) || p.r->prot.scheme != LFAC_SCHEME_NONE ||
        (params->scheme != LFAC_SCHEME_FULL && params->scheme != LFAC_SCHEME_SUBSAMPLE) ||
        (params->scheme == LFAC_SCHEME_SUBSAMPLE && params->subsample_enc_len < 16) ||
        (params->scheme == LFAC_SCHEME_FULL && params->subsample_enc_len != 0) ||
        params->n_keys != p.r->prot.key_count) {
        st = LFAC_ERR_REJECTED;
        goto done;
    }
    p.ciphers = malloc(params->n_keys * sizeof *p.ciphers);
    if (p.ciphers == NULL) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    for (i = 0; i < params->n_keys; i++) {
        lfac_cipher_init(&p.ciphers[i], params->keys[i].key);
    }
    /* Nothing has been written yet. After this, every step is one whose
     * inputs were just checked. */
    st = crypt_chunks(&p, 1);
    if (st == LFAC_OK) {
        st = rewrite_head(&p, 1, params->keys);
    }
    if (st == LFAC_OK) {
        st = crypt_audi(&p);
    }
    if (st == LFAC_OK) {
        st = crypt_chunks(&p, 0);
    }
    if (st == LFAC_OK) {
        st = rewrite_checksums(&p);
    }
done:
    free(p.ciphers);
    lfac_reader_close(p.r);
    return st;
}

lfac_status lfac_unprotect(const lfac_rw *f, const lfac_key *keys, size_t n_keys)
{
    pass p;
    size_t i, j;
    lfac_status st;

    memset(&p, 0, sizeof p);
    st = open_for_pass(f, &p.r);
    if (st != LFAC_OK) {
        return st;
    }
    p.f = f;
    p.scheme = p.r->prot.scheme;
    p.subsample = p.r->prot.subsample_enc_len;
    p.per_chapter = p.r->prot.key_granularity == 1;
    memcpy(p.nonce, p.r->header.enc_nonce, 8);

    if (!(p.r->header.flags & LFAC_FLAG_ENCRYPTED) || p.scheme == LFAC_SCHEME_NONE) {
        st = LFAC_ERR_REJECTED;
        goto done;
    }
    p.ciphers = malloc(p.r->prot.key_count * sizeof *p.ciphers);
    if (p.ciphers == NULL) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    for (i = 0; i < p.r->prot.key_count; i++) {
        for (j = 0; j < n_keys; j++) {
            if (memcmp(keys[j].key_id, p.r->prot.key_ids + 16 * i, 16) == 0) {
                break;
            }
        }
        if (j == n_keys) {
            st = LFAC_ERR_NO_KEY;
            goto done;
        }
        lfac_cipher_init(&p.ciphers[i], keys[j].key);
    }
    /* The payload first and the header last: until the header is
     * rewritten the file still says it is protected. */
    st = crypt_audi(&p);
    if (st == LFAC_OK) {
        st = crypt_chunks(&p, 0);
    }
    if (st == LFAC_OK) {
        st = rewrite_head(&p, 0, NULL);
    }
    if (st == LFAC_OK) {
        st = rewrite_checksums(&p);
    }
done:
    free(p.ciphers);
    lfac_reader_close(p.r);
    return st;
}
