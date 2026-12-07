/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "conform.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <opus.h>

#include "lfac/lfac_text.h"

#include "align.h"
#include "hash.h"
#include "cbor.h"
#include "crypt.h"
#include "le.h"
#include "meta_internal.h"
#include "reader_internal.h"
#include "utf8.h"

/*
 * Rule identifiers, in an order where every rule comes after the rules it
 * needs. The engine evaluates in this order, so a rule's needs are always
 * settled before it runs.
 */
enum {
    R_HDR_MAGIC_VERSION, R_HDR_CRC_VARIANT, R_HDR_CODEC_CHANNELS, R_HDR_FLAG_RESERVED,
    R_HDR_PRESKIP_LATTICE, R_HDR_CORE_BOUND, R_SECT_FRAMING_BOUNDS, R_HDR_OFFSETS,
    R_HDR_FLAGS_SECTIONS, R_SECT_ORDER, R_SECT_ALIGN, R_SECT_SFLAGS_COMPRESS,
    R_PROT_SFLAGS_SECTION, R_META_WELLFORMED, R_META_CBOR_DETERMINISTIC, R_META_BODY_CAP,
    R_META_KEYS_VALID, R_PROT_FIELDS_VALID, R_CHAP_RECORDS_VALID, R_PROT_KEYCOUNT,
    R_PROT_SCHEME_FLAG, R_AUDI_RECORDS_TILE, R_AUDI_PLEN_NONZERO, R_HDR_DURATION_RECORDS,
    R_AUDI_FRAME_DURATION, R_SEEK_QUANTUM_VALID, R_SEEK_BODY_CONSISTENT, R_SEEK_ENTRY_EXACT,
    R_SEEK_PKTOFF_BOUNDS, R_CHAP_SEEK_ENTRY, R_TRSC_DIR_VALID, R_SYNC_EDITION_COUNT,
    R_SYNC_DESCRIPTOR_WALK, R_CDAT_CHUNK_LEN, R_CDAT_CHUNK_BOUNDS, R_CDAT_CHUNK_ORDER,
    R_CHUNK_ENC_CONJUNCTION, R_CHUNK_ZSTD_FRAME, R_CHUNK_VARINT_BOUND, R_CHUNK_STREAM_VALID,
    R_FOOT_RECORDS_TILE, R_FOOT_END_RECORD, R_FOOT_HASH, R_FOOT_RECORD_LENGTHS,
    R_FOOT_RECORD_ORDER, R_FOOT_TABLE_SCOPE, R_FOOT_FILE_HASH, R_FOOT_SECTION_HASH,
    R_FOOT_WAVEFORM_COUNT, R_FOOT_SAMPLES_RANGE, R_FOOT_SAMPLES_DURATION,
    R_FOOT_PAUSEMAP_ORDER, R_META_COVER_REF, R_TEXT_UTF8, R_RESERVED_ZERO,
    R_AUDI_CHAPTER_INDEPENDENT
};

#define MAX_SECTIONS 65535u /* FOOT record 0x01 counts sections in a u16 (A.13) */
#define CORE_BOUND 2097152u
#define END_RECORD_LEN 30u
#define REC_HEADER_LEN 6u
#define MAX_NEEDS 3

/* A.15's two conventions that are not repeated in the Needs column. */
#define NEEDS_FRAMING 0x1u /* reads past the 64-byte header */
#define NEEDS_FOOTER 0x2u  /* "Footer": RECORDS-TILE, END-RECORD and HASH */

typedef struct rec {
    uint8_t rtag;
    uint8_t reserved;
    uint32_t rlen;
    size_t body; /* offset of the record body inside ctx.foot */
} rec;

typedef struct chap_rec {
    uint64_t start_ms;
    uint32_t seek_entry;
    uint8_t depth, reserved;
    size_t title; /* offset of the title inside ctx.chap */
    size_t title_len;
} chap_rec;

typedef struct cdesc {
    uint64_t off;
    uint32_t comp_len, raw_len;
    unsigned domain;
    uint32_t chapter;
    uint8_t scheme; /* the edition's locator_scheme; unused for TRSC */
    int ciphertext; /* A.8: sflags bit 1 on the addressing section and header flag bit 0 */
} cdesc;

typedef struct ctx {
    const lfac_source *src;
    lfac_role role;
    lfac_conform_report *rep;
    lfac_status io; /* first I/O or memory failure; aborts the run */

    uint8_t hdr[LFAC_HEADER_LEN];
    int have_hdr;
    uint16_t flags;
    uint16_t pre_skip;
    uint64_t duration_ms, seek_off, payload_off, footer_off, first_off;

    lfac_section *secs; /* as walked; FOOT, when found, is last */
    size_t nsec;
    int first[LFAC_SECT_UNKNOWN]; /* index of the first section of each kind, or -1 */

    uint64_t n_records; /* N, valid once AUDI-RECORDS-TILE has passed */

    uint8_t *foot; /* FOOT's body */
    size_t foot_len;
    rec *recs; /* valid once FOOT-RECORDS-TILE has passed */
    size_t nrecs;

    uint8_t *sync; /* SYNC's body */
    size_t sync_len;
    int sync_loaded;

    uint8_t *meta; /* META's body */
    size_t meta_len;
    int meta_loaded;
    uint8_t *prot; /* PROT's body */
    size_t prot_len;

    uint8_t *chap; /* CHAP's body */
    size_t chap_len;
    chap_rec *chaps; /* valid once CHAP-RECORDS-VALID has passed */
    size_t nchaps;

    /* Keys, when the caller supplied any (A.15: "keys"). They are matched
     * to PROT's key slots by ID the first time a rule needs one. */
    const lfac_key *keys;
    size_t n_keys;
    lfac_cipher *ciphers; /* one per key slot */
    uint8_t *held;
    int keys_state;       /* 0 not tried, 1 usable, -1 cannot be used */

    uint8_t *trsc; /* TRSC's body, valid once TRSC-DIR-VALID has passed with a TRSC present */
    size_t trsc_len;

    /* Every non-zero chunk descriptor in TRSC and SYNC, in A.12's order:
     * by chapter, then by domain (0 is TRSC, 1 + e is SYNC edition e). */
    struct cdesc *chunks;
    size_t nchunks;
    int chunks_collected;
    /* What one pass over the chunks' contents found. The three chunk
     * rules and two by-part rules all read it. */
    int scanned, scan_ciphertext;
    /* Sized like lfac_rule_report.detail, where these end up. The longest
     * message is 107 bytes around a chunk name of at most 79, and GCC's
     * -Wformat-truncation rejects a buffer that cannot hold it. */
    char frame_fail[200], varint_fail[200], stream_fail[200], utf8_fail[200], flags_fail[200];

    uint8_t *seek; /* SEEK's body */
    size_t seek_len;
    uint32_t quantum_ms;
} ctx;

typedef lfac_rule_result (*check_fn)(ctx *c, char *detail);

typedef struct rule_def {
    const char *name;
    check_fn check; /* NULL for a rule with no check yet */
    unsigned conv;
    int nneeds;
    int needs[MAX_NEEDS];
} rule_def;

static lfac_rule_result fail(char *detail, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof ((lfac_rule_report *)0)->detail, fmt, ap);
    va_end(ap);
    return LFAC_RULE_FAIL;
}

static lfac_rule_result missing(char *detail, const char *section)
{
    /* A.15: when a required section is missing, the rules that read it
     * directly are not evaluated. SECT-ORDER carries the failure. */
    snprintf(detail, sizeof ((lfac_rule_report *)0)->detail, "required section %s is missing",
             section);
    return LFAC_RULE_NOT_EVALUATED;
}

/* A read the tool cannot do without. A failure here is the tool's, not
 * the file's: every range is checked against the file size first. */
static int rd(ctx *c, uint64_t off, void *dst, size_t len)
{
    lfac_status st = lfac_source_read(c->src, off, dst, len);
    if (st != LFAC_OK && c->io == LFAC_OK) {
        c->io = st;
    }
    return st == LFAC_OK;
}

static const lfac_section *sect(const ctx *c, lfac_section_kind k)
{
    return c->first[k] >= 0 ? &c->secs[c->first[k]] : NULL;
}

/* Sections before FOOT: what FOOT records 0x01 and 0x02 list (A.13). */
static size_t sections_before_foot(const ctx *c)
{
    return c->first[LFAC_SECT_FOOT] >= 0 ? (size_t)c->first[LFAC_SECT_FOOT] : c->nsec;
}

static const rec *find_rec(const ctx *c, uint8_t rtag)
{
    size_t i;
    for (i = 0; i < c->nrecs; i++) {
        if (c->recs[i].rtag == rtag) {
            return &c->recs[i];
        }
    }
    return NULL;
}

/* ---- header rules: these read only the 64-byte header ------------------ */

static lfac_rule_result hdr_magic_version(ctx *c, char *d)
{
    if (!c->have_hdr) {
        return fail(d, "file is shorter than the 64-byte header");
    }
    if (memcmp(c->hdr, "LFAC", 4) != 0) {
        return fail(d, "magic is not LFAC");
    }
    if (c->hdr[4] != 1) {
        return fail(d, "version_major is %u", c->hdr[4]);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result hdr_crc_variant(ctx *c, char *d)
{
    uint32_t stored = lfac_load_le32(c->hdr + 0x3C);
    uint32_t actual = lfac_crc32(c->hdr, 0x3C);
    if (stored != actual) {
        return fail(d, "stored 0x%08x, computed 0x%08x", stored, actual);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result hdr_codec_channels(ctx *c, char *d)
{
    if (c->hdr[8] != 0x01) {
        return fail(d, "codec_id is 0x%02x", c->hdr[8]);
    }
    if (c->hdr[9] != 1 && c->hdr[9] != 2) {
        return fail(d, "channels is %u", c->hdr[9]);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result hdr_flag_reserved(ctx *c, char *d)
{
    return (c->flags & LFAC_FLAG_RESERVED2) ? fail(d, "header flag bit 2 is set")
                                            : LFAC_RULE_PASS;
}

static lfac_rule_result hdr_preskip_lattice(ctx *c, char *d)
{
    return c->pre_skip % 960u ? fail(d, "pre_skip is %u", c->pre_skip) : LFAC_RULE_PASS;
}

static lfac_rule_result hdr_core_bound(ctx *c, char *d)
{
    /* The header's value, whatever the walk finds (A.15). */
    return c->payload_off > CORE_BOUND
               ? fail(d, "payload_off is %llu", (unsigned long long)c->payload_off)
               : LFAC_RULE_PASS;
}

/* ---- the section walk ---------------------------------------------------- */

static lfac_rule_result sect_framing_bounds(ctx *c, char *d)
{
    uint64_t off = c->first_off;
    const uint64_t size = c->src->size;

    for (;;) {
        uint8_t f[LFAC_FRAMING_LEN];
        lfac_section s;
        lfac_section *grown;
        uint64_t body_end, next;

        if (off > size || size - off < LFAC_FRAMING_LEN) {
            return fail(d, "framing at %llu runs past the end of the file",
                        (unsigned long long)off);
        }
        if (c->nsec >= MAX_SECTIONS) {
            return fail(d, "more than 65535 sections");
        }
        if (!rd(c, off, f, sizeof f)) {
            return LFAC_RULE_FAIL;
        }
        memset(&s, 0, sizeof s);
        memcpy(s.tag, f, 4);
        s.kind = lfac_section_kind_of(s.tag);
        s.sflags = lfac_load_le32(f + 4);
        s.body_len = lfac_load_le64(f + 8);
        s.offset = off;
        s.body_off = off + LFAC_FRAMING_LEN;
        if (s.body_len > size - s.body_off) {
            return fail(d, "body of the section at %llu runs past the end of the file",
                        (unsigned long long)off);
        }
        body_end = s.body_off + s.body_len;
        /* FOOT has no padding: the end record is the last bytes of the
         * file (A.13). Every other section is padded to the 8-byte grid. */
        if (s.kind == LFAC_SECT_FOOT) {
            next = body_end;
        } else if (lfac_align8(body_end, &next) != LFAC_OK || next > size) {
            return fail(d, "padding after the section at %llu runs past the end of the file",
                        (unsigned long long)off);
        }
        s.framed_len = next - off;

        grown = realloc(c->secs, (c->nsec + 1) * sizeof *grown);
        if (grown == NULL) {
            c->io = LFAC_ERR_NOMEM;
            return LFAC_RULE_FAIL;
        }
        c->secs = grown;
        c->secs[c->nsec] = s;
        if (s.kind != LFAC_SECT_UNKNOWN && c->first[s.kind] < 0) {
            c->first[s.kind] = (int)c->nsec;
        }
        c->nsec++;

        if (s.kind == LFAC_SECT_FOOT) {
            if (next != size) {
                return fail(d, "FOOT ends at %llu, the file at %llu",
                            (unsigned long long)next, (unsigned long long)size);
            }
            return LFAC_RULE_PASS;
        }
        if (next == size) {
            /* The walk ended exactly at the end of the file. That there
             * was no FOOT is SECT-ORDER's failure, not this rule's. */
            return LFAC_RULE_PASS;
        }
        off = next;
    }
}

static lfac_rule_result hdr_offsets(ctx *c, char *d)
{
    const lfac_section *seek = sect(c, LFAC_SECT_SEEK);
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    const lfac_section *foot = sect(c, LFAC_SECT_FOOT);

    if (c->first_off != LFAC_HEADER_LEN) {
        return fail(d, "first_section_off is %llu, must be 64",
                    (unsigned long long)c->first_off);
    }
    if (seek == NULL || seek->offset != c->seek_off) {
        return fail(d, "seek_index_off does not point at SEEK's framing");
    }
    if (audi == NULL || audi->offset != c->payload_off) {
        return fail(d, "payload_off does not point at AUDI's framing");
    }
    if (foot == NULL || foot->offset != c->footer_off) {
        return fail(d, "footer_off does not point at FOOT's framing");
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result hdr_flags_sections(ctx *c, char *d)
{
    int trsc = sect(c, LFAC_SECT_TRSC) != NULL;
    int sync = sect(c, LFAC_SECT_SYNC) != NULL;
    int cdat = sect(c, LFAC_SECT_CDAT) != NULL;

    if (((c->flags & LFAC_FLAG_TRSC) != 0) != trsc) {
        return fail(d, "flag bit 1 is %s and TRSC is %s",
                    (c->flags & LFAC_FLAG_TRSC) ? "set" : "clear", trsc ? "present" : "absent");
    }
    if (((c->flags & LFAC_FLAG_SYNC) != 0) != sync) {
        return fail(d, "flag bit 3 is %s and SYNC is %s",
                    (c->flags & LFAC_FLAG_SYNC) ? "set" : "clear", sync ? "present" : "absent");
    }
    if (cdat != (trsc || sync)) {
        return fail(d, "CDAT is %s", cdat ? "present with no TRSC or SYNC"
                                          : "absent with TRSC or SYNC present");
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result sect_order(ctx *c, char *d)
{
    static const char *const names[] = {"META", "PROT", "CHAP", "TRSC", "SYNC",
                                        "SEEK", "AUDI", "CDAT", "FOOT"};
    static const int required[] = {LFAC_SECT_META, LFAC_SECT_PROT, LFAC_SECT_CHAP,
                                   LFAC_SECT_SEEK, LFAC_SECT_AUDI, LFAC_SECT_FOOT};
    int seen[LFAC_SECT_UNKNOWN] = {0};
    int last = -1;
    size_t i;

    if (c->nsec == 0 || c->secs[0].kind != LFAC_SECT_META) {
        return fail(d, "the first section is not META");
    }
    for (i = 0; i < c->nsec; i++) {
        lfac_section_kind k = c->secs[i].kind;
        if (k == LFAC_SECT_UNKNOWN) {
            /* A 1.0 writer must not emit one. A reader skips it (A.2). */
            if (c->role == LFAC_ROLE_WRITER) {
                return fail(d, "unrecognized section at %llu",
                            (unsigned long long)c->secs[i].offset);
            }
            continue;
        }
        if (seen[k]) {
            return fail(d, "%s appears more than once", names[k]);
        }
        if ((int)k < last) {
            return fail(d, "%s is out of order", names[k]);
        }
        seen[k] = 1;
        last = (int)k;
    }
    for (i = 0; i < sizeof required / sizeof required[0]; i++) {
        if (!seen[required[i]]) {
            return fail(d, "required section %s is missing", names[required[i]]);
        }
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result sect_align(ctx *c, char *d)
{
    size_t i;
    for (i = 0; i < c->nsec; i++) {
        const lfac_section *s = &c->secs[i];
        uint8_t pad[8];
        size_t n, j;

        if (!lfac_is_aligned8(s->offset)) {
            return fail(d, "section at %llu is off the 8-byte boundary",
                        (unsigned long long)s->offset);
        }
        /* Non-zero padding fails a writer. A reader ignores it (A.15). */
        if (c->role != LFAC_ROLE_WRITER) {
            continue;
        }
        n = (size_t)(s->framed_len - LFAC_FRAMING_LEN - s->body_len);
        if (n == 0) {
            continue;
        }
        if (!rd(c, s->body_off + s->body_len, pad, n)) {
            return LFAC_RULE_FAIL;
        }
        for (j = 0; j < n; j++) {
            if (pad[j] != 0) {
                return fail(d, "non-zero padding after the section at %llu",
                            (unsigned long long)s->offset);
            }
        }
    }
    return LFAC_RULE_PASS;
}

static int is_optional(lfac_section_kind k)
{
    return k == LFAC_SECT_TRSC || k == LFAC_SECT_SYNC || k == LFAC_SECT_CDAT ||
           k == LFAC_SECT_UNKNOWN;
}

static lfac_rule_result sect_sflags_compress(ctx *c, char *d)
{
    size_t i;
    for (i = 0; i < c->nsec; i++) {
        const lfac_section *s = &c->secs[i];
        if ((s->sflags & LFAC_SFLAG_COMPRESSED) == 0) {
            continue;
        }
        /* A reader skips an optional section that has the bit set and
         * rejects the file for any other (A.4). */
        if (c->role == LFAC_ROLE_READER && is_optional(s->kind)) {
            continue;
        }
        return fail(d, "sflags bit 0 is set on the section at %llu",
                    (unsigned long long)s->offset);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result prot_sflags_section(ctx *c, char *d)
{
    size_t i;
    for (i = 0; i < c->nsec; i++) {
        const lfac_section *s = &c->secs[i];
        if ((s->sflags & LFAC_SFLAG_CHUNKS_ENCRYPTED) != 0 && s->kind != LFAC_SECT_TRSC &&
            s->kind != LFAC_SECT_SYNC) {
            return fail(d, "sflags bit 1 is set on the section at %llu",
                        (unsigned long long)s->offset);
        }
    }
    return LFAC_RULE_PASS;
}

/* ---- AUDI ------------------------------------------------------------------ */

static lfac_rule_result audi_records_tile(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    lfac_status st;

    if (audi == NULL) {
        return missing(d, "AUDI");
    }
    st = lfac_audi_walk(c->src, audi, &c->n_records);
    if (st == LFAC_OK) {
        return LFAC_RULE_PASS;
    }
    if (st == LFAC_ERR_AUDI_TILE) {
        return fail(d, "the record walk does not end on body_len");
    }
    if (st == LFAC_ERR_AUDI_PLEN_ZERO) {
        /* A plen of 0 also stops the tiling walk: N cannot be counted. */
        return fail(d, "the record walk stops at a record with plen 0");
    }
    c->io = st;
    return LFAC_RULE_FAIL;
}

static lfac_rule_result audi_plen_nonzero(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    uint64_t n;
    lfac_status st;

    if (audi == NULL) {
        return missing(d, "AUDI");
    }
    /* The walk stops at the first fault, so a plen of 0 is seen only if
     * nothing before it broke the tiling. That is the most a walk over
     * length-prefixed records can establish. */
    st = lfac_audi_walk(c->src, audi, &n);
    if (st == LFAC_ERR_AUDI_PLEN_ZERO) {
        return fail(d, "a record has plen 0");
    }
    if (st != LFAC_OK && st != LFAC_ERR_AUDI_TILE) {
        c->io = st;
        return LFAC_RULE_FAIL;
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result hdr_duration_records(ctx *c, char *d)
{
    const uint64_t n = c->n_records;
    /* (N - 1) x 20 < duration_ms <= N x 20 (A.10). N is bounded by the
     * file size, so the products cannot wrap. */
    if (c->duration_ms > n * 20u || (n > 0 && c->duration_ms <= (n - 1) * 20u)) {
        return fail(d, "duration_ms is %llu for %llu records",
                    (unsigned long long)c->duration_ms, (unsigned long long)n);
    }
    return LFAC_RULE_PASS;
}

/* ---- keys ------------------------------------------------------------------- */

/*
 * Match the supplied keys to PROT's slots. Usable only when PROT's fields
 * are sound, and, for per-chapter keys, the chapter table is too: key
 * spans are defined by it (A.6).
 */
static int keys_ready(ctx *c)
{
    size_t i, j, count;

    if (c->keys_state != 0) {
        return c->keys_state > 0;
    }
    c->keys_state = -1;
    if (c->n_keys == 0 || c->rep->rules[R_PROT_FIELDS_VALID].result != LFAC_RULE_PASS ||
        c->rep->rules[R_PROT_KEYCOUNT].result != LFAC_RULE_PASS) {
        return 0;
    }
    count = lfac_load_le16(c->prot + 4);
    c->ciphers = calloc(count ? count : 1, sizeof *c->ciphers);
    c->held = calloc(count ? count : 1, 1);
    if (c->ciphers == NULL || c->held == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return 0;
    }
    for (i = 0; i < count; i++) {
        for (j = 0; j < c->n_keys; j++) {
            if (memcmp(c->keys[j].key_id, c->prot + 8 + 16 * i, 16) == 0) {
                lfac_cipher_init(&c->ciphers[i], c->keys[j].key);
                c->held[i] = 1;
                break;
            }
        }
    }
    c->keys_state = 1;
    return 1;
}

/* The cipher for chapter k's audio and chunks, or NULL if it is not held. */
static lfac_cipher *chapter_cipher(ctx *c, size_t k)
{
    const size_t slot = c->prot[1] == 0x01 ? k : 0;
    return keys_ready(c) && c->held[slot] ? &c->ciphers[slot] : NULL;
}

/*
 * Decrypt the first n bytes of the payload of packet s, of plen bytes,
 * in place. *k is the caller's chapter cursor: packets arrive in order,
 * so the chapter only moves forward (A.6: re-keyed at every P(k)).
 * Returns 0 if the key is not held.
 */
static int decrypt_payload(ctx *c, uint64_t s, size_t *k, uint8_t *payload, size_t plen,
                           size_t n)
{
    lfac_cipher *cipher;
    size_t enc = plen;

    while (*k + 1 < c->nchaps && c->chaps[*k + 1].start_ms / 20 <= s) {
        (*k)++;
    }
    cipher = chapter_cipher(c, *k);
    if (cipher == NULL) {
        return 0;
    }
    /* Scheme 0x02 covers only the first min(plen, subsample_enc_len). */
    if (c->prot[0] == 0x02 && enc > lfac_load_le16(c->prot + 2)) {
        enc = lfac_load_le16(c->prot + 2);
    }
    lfac_ctr_xor(cipher, c->hdr + 0x34, s, 0, payload, n < enc ? n : enc);
    return 1;
}

static lfac_rule_result no_keys(char *d, const char *what)
{
    snprintf(d, sizeof ((lfac_rule_report *)0)->detail, "keys were not supplied: %s", what);
    return LFAC_RULE_NOT_EVALUATED;
}

/*
 * AUDI-FRAME-DURATION (A.10): every packet is exactly one 20 ms frame.
 * Both conditions are needed. One Opus frame can last 2.5, 5, 10, 20, 40
 * or 60 ms, so a frame count of 1 alone admits five durations that are
 * illegal here, and a 60 ms packet would shift every implicit timestamp
 * and AES sequence number after it.
 *
 * Both answers come from the first one or two bytes of the payload, so
 * only those are read.
 */
static lfac_rule_result audi_frame_duration(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    enum { WINDOW = 65536 };
    uint8_t *win;
    uint64_t o = 0, win_off = 0, index = 0;
    size_t win_len = 0;
    const int encrypted = (c->flags & LFAC_FLAG_ENCRYPTED) != 0;
    size_t chapter = 0;
    lfac_rule_result r = LFAC_RULE_PASS;

    /* In a protected file the payloads are ciphertext. Without the keys
     * there is nothing to parse (A.15: "keys"). */
    if (encrypted && !keys_ready(c)) {
        return no_keys(d, "the payloads are ciphertext");
    }
    win = malloc(WINDOW);
    if (win == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    /* AUDI-RECORDS-TILE has passed, so the walk cannot run off the body. */
    while (o < audi->body_len && r == LFAC_RULE_PASS) {
        size_t plen, need, at;

        if (o < win_off || o + 4 > win_off + win_len) {
            const uint64_t want = audi->body_len - o;
            win_len = want < WINDOW ? (size_t)want : WINDOW;
            win_off = o;
            if (!rd(c, audi->body_off + o, win, win_len)) {
                r = LFAC_RULE_FAIL;
                break;
            }
        }
        at = (size_t)(o - win_off);
        plen = lfac_load_le16(win + at);
        need = plen < 2 ? plen : 2;
        if (at + 2 + need <= win_len) {
            unsigned char head[2];
            const unsigned char *pkt = head;
            int frames, samples;
            /* The two bytes are copied, so the window keeps the file's
             * own bytes whether or not they are decrypted. */
            memcpy(head, win + at + 2, need);
            if (encrypted && !decrypt_payload(c, index, &chapter, head, plen, need)) {
                r = no_keys(d, "the key for some chapter is missing");
                break;
            }
            frames = opus_packet_get_nb_frames(pkt, (opus_int32)plen);
            samples = opus_packet_get_samples_per_frame(pkt, 48000);
            if (frames != 1) {
                r = fail(d, "record %llu holds %d frames", (unsigned long long)index, frames);
            } else if (samples != 960) {
                r = fail(d, "record %llu holds a %.1f ms frame", (unsigned long long)index,
                         samples / 48.0);
            }
        }
        o += 2 + plen;
        index++;
    }
    free(win);
    return r;
}

/*
 * AUDI-CHAPTER-INDEPENDENT (A.15): advisory. For each chapter, decode from
 * P(k) with a fresh decoder and compare, packet by packet, with the
 * continuous decode. Report the first packet index from which every
 * packet is converged, over the next INDEP_HORIZON packets.
 *
 * A packet is converged when the error is under -40 dB relative to the
 * continuous decode, or when the continuous decode of that packet is
 * itself silent: at or below INDEP_SILENT_DBFS. Two decodes that are
 * identical are converged whatever their level.
 *
 * The silence clause is there because chapter starts sit in pauses, and
 * pauses are where DTX is. A decoder that starts inside a DTX run gets
 * only 1-byte packets and makes comfort noise from its own state, so
 * relative to room tone it "disagrees" completely until a real packet
 * arrives. That is two realizations of noise, not an unconverged decode.
 * The figure by relative error alone is reported beside it.
 *
 * It never fails. What it found is in the detail.
 */
#define INDEP_HORIZON 50
#define INDEP_RATIO 1e-4       /* -40 dB, as a ratio of energies */
#define INDEP_SILENT_POWER 1e-5 /* -50 dBFS, the pause threshold, as mean square */

typedef struct probe {
    OpusDecoder *dec;
    uint64_t first;  /* P(k) */
    size_t chapter;  /* the first chapter that starts on it */
    int seen;        /* packets compared so far */
    int converged;   /* first index from which the error stays under */
    int converged_rel; /* the same, by relative error alone */
} probe;

static lfac_rule_result audi_chapter_independent(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    const size_t dn = sizeof ((lfac_rule_report *)0)->detail;
    const int channels = c->hdr[9] == 2 ? 2 : 1;
    enum { WINDOW = 1 << 20, MAX_PROBES = 8 };
    probe probes[MAX_PROBES];
    int n_probes = 0, err = 0, i, undecodable = 0;
    OpusDecoder *cont = NULL;
    float *a = NULL, *b = NULL;
    uint8_t *win = NULL;
    uint64_t o = 0, win_off = 0, s = 0;
    size_t win_len = 0, next = 0;
    /* What was found, over the chapters that start after packet 0. */
    size_t measured = 0, within1 = 0, within4 = 0, late = 0, never = 0, skipped = 0;
    const int encrypted = (c->flags & LFAC_FLAG_ENCRYPTED) != 0;
    size_t key_chapter = 0;
    uint8_t *clear = NULL;
    int keyless = 0;
    size_t worst_chapter = 0, rel_within1 = 0, rel_within4 = 0;
    int worst = -1, rel_worst = -1;

    if (encrypted && !keys_ready(c)) {
        return no_keys(d, "the payloads are ciphertext");
    }
    while (next < c->nchaps && c->chaps[next].start_ms / 20 == 0) {
        next++; /* P(k) = 0 is the continuous decode itself */
    }
    if (next == c->nchaps) {
        snprintf(d, dn, "no chapter starts after packet 0");
        return LFAC_RULE_PASS;
    }
    cont = opus_decoder_create(48000, channels, &err);
    a = malloc(960 * 2 * sizeof *a);
    b = malloc(960 * 2 * sizeof *b);
    win = malloc(WINDOW);
    clear = malloc(65536);
    if (cont == NULL || a == NULL || b == NULL || win == NULL || clear == NULL) {
        c->io = LFAC_ERR_NOMEM;
        goto done;
    }
    while (o < audi->body_len && (next < c->nchaps || n_probes > 0)) {
        size_t plen, at;
        const unsigned char *pkt;

        if (o < win_off || o + 2 + 65535 > win_off + win_len) {
            const uint64_t want = audi->body_len - o;
            if (o < win_off || want > win_len - (size_t)(o - win_off)) {
                win_len = want < WINDOW ? (size_t)want : WINDOW;
                win_off = o;
                if (!rd(c, audi->body_off + o, win, win_len)) {
                    goto done;
                }
            }
        }
        at = (size_t)(o - win_off);
        plen = lfac_load_le16(win + at);
        pkt = win + at + 2;
        if (encrypted) {
            memcpy(clear, pkt, plen);
            if (!decrypt_payload(c, s, &key_chapter, clear, plen, plen)) {
                keyless = 1;
                break;
            }
            pkt = clear;
        }

        while (next < c->nchaps && c->chaps[next].start_ms / 20 <= s) {
            /* Chapters that share a packet share a result. With more
             * chapters starting inside one horizon than there are probes,
             * the extra ones go unmeasured and are counted as such. */
            if (c->chaps[next].start_ms / 20 == s &&
                (n_probes == 0 || probes[n_probes - 1].first != s)) {
                if (n_probes < MAX_PROBES &&
                    (probes[n_probes].dec = opus_decoder_create(48000, channels, &err)) != NULL) {
                    probes[n_probes].first = s;
                    probes[n_probes].chapter = next;
                    probes[n_probes].seen = 0;
                    probes[n_probes].converged = 0;
                    probes[n_probes].converged_rel = 0;
                    n_probes++;
                } else {
                    skipped++;
                }
            }
            next++;
        }

        if (opus_decode_float(cont, pkt, (opus_int32)plen, a, 960, 0) != 960) {
            undecodable = 1;
            break;
        }
        for (i = 0; i < n_probes; i++) {
            probe *p = &probes[i];
            double num = 0, den = 0;
            int k;

            if (opus_decode_float(p->dec, pkt, (opus_int32)plen, b, 960, 0) != 960) {
                undecodable = 1;
                break;
            }
            for (k = 0; k < 960 * channels; k++) {
                const double e = (double)a[k] - (double)b[k];
                num += e * e;
                den += (double)a[k] * (double)a[k];
            }
            if (num > 0 && num >= INDEP_RATIO * den) {
                p->converged_rel = p->seen + 1;
                if (den / (960.0 * channels) > INDEP_SILENT_POWER) {
                    p->converged = p->seen + 1;
                }
            }
            p->seen++;
        }
        if (undecodable) {
            break;
        }
        o += 2 + plen;
        s++;
        /* Retire the probes that have run their horizon, or the file. */
        for (i = 0; i < n_probes;) {
            probe *p = &probes[i];
            if (p->seen < INDEP_HORIZON && o < audi->body_len) {
                i++;
                continue;
            }
            measured++;
            if (p->converged >= p->seen) {
                never++;
            } else if (p->converged <= 1) {
                within1++;
            } else if (p->converged <= 4) {
                within4++;
            } else {
                late++;
            }
            if (p->converged > worst) {
                worst = p->converged;
                worst_chapter = p->chapter;
            }
            rel_within1 += p->converged_rel <= 1;
            rel_within4 += p->converged_rel <= 4;
            if (p->converged_rel > rel_worst) {
                rel_worst = p->converged_rel;
            }
            opus_decoder_destroy(p->dec);
            memmove(p, p + 1, (size_t)(n_probes - i - 1) * sizeof *p);
            n_probes--;
        }
    }
    if (keyless) {
        snprintf(d, dn, "keys were not supplied: the key for some chapter is missing");
    } else if (undecodable) {
        snprintf(d, dn, "record %llu does not decode: nothing to compare",
                 (unsigned long long)s);
    } else {
        snprintf(d, dn,
                 "%zu boundaries: converged at index 0-1: %zu, 2-4: %zu, later: %zu, "
                 "not within %d packets: %zu; worst %d at chapter %zu. By relative error "
                 "alone: 0-1: %zu, 0-4: %zu, worst %d%s",
                 measured, within1, within4, late, INDEP_HORIZON, never, worst, worst_chapter,
                 rel_within1, rel_within4, rel_worst,
                 skipped ? "; some too close to measure" : "");
    }
done:
    for (i = 0; i < n_probes; i++) {
        opus_decoder_destroy(probes[i].dec);
    }
    if (cont != NULL) {
        opus_decoder_destroy(cont);
    }
    free(a);
    free(b);
    free(win);
    free(clear);
    if (keyless && c->io == LFAC_OK) {
        return LFAC_RULE_NOT_EVALUATED;
    }
    return c->io == LFAC_OK ? LFAC_RULE_PASS : LFAC_RULE_FAIL;
}

/* ---- SYNC ------------------------------------------------------------------ */

/* Returns 1 with the body loaded, 0 if SYNC is absent, -1 on a tool error. */
static int load_sync(ctx *c)
{
    const lfac_section *s = sect(c, LFAC_SECT_SYNC);
    if (s == NULL) {
        return 0;
    }
    if (c->sync_loaded) {
        return 1;
    }
    if (s->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return -1;
    }
    c->sync = malloc((size_t)s->body_len + 1);
    if (c->sync == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return -1;
    }
    if (!rd(c, s->body_off, c->sync, (size_t)s->body_len)) {
        return -1;
    }
    c->sync_len = (size_t)s->body_len;
    c->sync_loaded = 1;
    return 1;
}

static lfac_rule_result sync_edition_count(ctx *c, char *d)
{
    int have = load_sync(c);
    unsigned count;
    if (have == 0) {
        return LFAC_RULE_PASS; /* nothing to check is a pass (A.15) */
    }
    if (have < 0) {
        return LFAC_RULE_FAIL;
    }
    if (c->sync_len < 2) {
        return fail(d, "SYNC body is too short to hold edition_count");
    }
    count = lfac_load_le16(c->sync);
    if (count > LFAC_SYNC_MAX_EDITIONS) {
        return fail(d, "edition_count is %u", count);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result sync_descriptor_walk(ctx *c, char *d)
{
    const lfac_section *chap = sect(c, LFAC_SECT_CHAP);
    int have = load_sync(c);
    uint8_t cc[4];
    uint32_t chapters;
    size_t count, e, o;

    if (have == 0) {
        return LFAC_RULE_PASS;
    }
    if (have < 0) {
        return LFAC_RULE_FAIL;
    }
    /* The one value this rule needs from CHAP, chapter_count, is read
     * directly here, so the rule does not wait on the whole chapter
     * table being valid. */
    if (chap == NULL) {
        return missing(d, "CHAP");
    }
    if (chap->body_len < 4) {
        return fail(d, "CHAP is too short to hold chapter_count");
    }
    if (!rd(c, chap->body_off, cc, sizeof cc)) {
        return LFAC_RULE_FAIL;
    }
    chapters = lfac_load_le32(cc);

    if (c->sync_len < 8) {
        return fail(d, "SYNC body is shorter than its 8-byte head");
    }
    /* Walked here without the 127-edition cap, which is its own rule. A
     * file with 128 well-formed descriptors passes this one. */
    count = lfac_load_le16(c->sync);
    o = 8;
    for (e = 0; e < count; e++) {
        size_t remaining = c->sync_len - o;
        uint16_t id_len;
        uint32_t dcount;
        uint64_t dir_len;

        if (remaining < 36) {
            return fail(d, "descriptor %zu runs past the body", e);
        }
        if (c->sync[o] != 0x01 && c->sync[o] < 0x80) {
            return fail(d, "descriptor %zu has locator_scheme 0x%02x", e, c->sync[o]);
        }
        if (c->sync[o + 1] != 0x01 && c->sync[o + 1] != 0x02) {
            return fail(d, "descriptor %zu has anchor_granularity 0x%02x", e, c->sync[o + 1]);
        }
        id_len = lfac_load_le16(c->sync + o + 2);
        if (remaining - 36 < (size_t)id_len + 4u) {
            return fail(d, "descriptor %zu runs past the body", e);
        }
        o += 36u + id_len;
        dcount = lfac_load_le32(c->sync + o);
        o += 4;
        dir_len = (uint64_t)dcount * 16u;
        if (dir_len > c->sync_len - o) {
            return fail(d, "descriptor %zu runs past the body", e);
        }
        if (dcount != chapters) {
            return fail(d, "descriptor %zu has chapter_count %u, CHAP has %u", e, dcount,
                        chapters);
        }
        o += (size_t)dir_len;
    }
    if (o != c->sync_len) {
        return fail(d, "%zu bytes are left after the last descriptor", c->sync_len - o);
    }
    return LFAC_RULE_PASS;
}

static int bad_text(lfac_span s)
{
    return !lfac_utf8_valid(s.p, s.n) || lfac_utf8_has_bom(s.p, s.n);
}

/* ---- TRSC, CDAT and chunks ------------------------------------------------ */

static lfac_rule_result trsc_dir_valid(ctx *c, char *d)
{
    const lfac_section *s = sect(c, LFAC_SECT_TRSC);
    uint8_t head[8];

    if (s == NULL) {
        return LFAC_RULE_PASS; /* nothing to check is a pass (A.15) */
    }
    if (s->body_len < 8) {
        return fail(d, "TRSC body is shorter than its 8-byte head");
    }
    if (!rd(c, s->body_off, head, sizeof head)) {
        return LFAC_RULE_FAIL;
    }
    if (lfac_load_le32(head) != c->nchaps) {
        return fail(d, "chapter_count is %u, CHAP has %zu", lfac_load_le32(head), c->nchaps);
    }
    if (head[4] != 0x01 && head[4] != 0x02) {
        return fail(d, "granularity is 0x%02x", head[4]);
    }
    if (s->body_len != 8 + 16 * (uint64_t)c->nchaps) {
        return fail(d, "body_len is %llu for %zu chapters", (unsigned long long)s->body_len,
                    c->nchaps);
    }
    c->trsc_len = (size_t)s->body_len;
    c->trsc = malloc(c->trsc_len);
    if (c->trsc == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    return rd(c, s->body_off, c->trsc, c->trsc_len) ? LFAC_RULE_PASS : LFAC_RULE_FAIL;
}

/*
 * Gather the non-zero descriptors. Called only by rules that need both
 * TRSC-DIR-VALID and SYNC-DESCRIPTOR-WALK, so both directories are sound
 * where they exist. Returns 0 on a tool failure.
 */
static int collect_chunks(ctx *c)
{
    const lfac_section *trsc = sect(c, LFAC_SECT_TRSC), *sync = sect(c, LFAC_SECT_SYNC);
    const int encrypted = (c->flags & LFAC_FLAG_ENCRYPTED) != 0;
    lfac_sync_edition *eds = NULL;
    size_t n_eds = 0, k, e, cap;

    if (c->chunks_collected) {
        return 1;
    }
    if (sync != NULL) {
        eds = malloc(LFAC_SYNC_MAX_EDITIONS * sizeof *eds);
        if (eds == NULL) {
            c->io = LFAC_ERR_NOMEM;
            return 0;
        }
        /* SYNC-DESCRIPTOR-WALK passed, but it does not apply the 127
         * cap. A file over the cap has SYNC skipped (SYNC-EDITION-COUNT),
         * so its chunks are not gathered. */
        if (lfac_sync_walk(c->sync, c->sync_len, eds, &n_eds) != LFAC_OK) {
            n_eds = 0;
        }
    }
    cap = (c->trsc != NULL ? c->nchaps : 0) + n_eds * c->nchaps;
    c->chunks = malloc((cap ? cap : 1) * sizeof *c->chunks);
    if (c->chunks == NULL) {
        free(eds);
        c->io = LFAC_ERR_NOMEM;
        return 0;
    }
    for (k = 0; k < c->nchaps; k++) {
        for (e = 0; e <= n_eds; e++) {
            const uint8_t *desc;
            cdesc *out = &c->chunks[c->nchunks];

            if (e == 0) {
                if (c->trsc == NULL) {
                    continue;
                }
                desc = c->trsc + 8 + 16 * k;
            } else {
                desc = c->sync + eds[e - 1].chunk_dir_off + 16 * k;
            }
            out->off = lfac_load_le64(desc);
            out->comp_len = lfac_load_le32(desc + 8);
            out->raw_len = lfac_load_le32(desc + 12);
            if (out->off == 0 && out->comp_len == 0 && out->raw_len == 0) {
                continue; /* a chapter with no chunk (A.8) */
            }
            out->domain = (unsigned)e;
            out->chapter = (uint32_t)k;
            out->scheme = e ? eds[e - 1].locator_scheme : 0;
            out->ciphertext =
                encrypted && (((e ? sync : trsc)->sflags & LFAC_SFLAG_CHUNKS_ENCRYPTED) != 0);
            c->nchunks++;
        }
    }
    free(eds);
    c->chunks_collected = 1;
    return 1;
}

static const char *chunk_name(const cdesc *k, char *buf, size_t n)
{
    if (k->domain == 0) {
        snprintf(buf, n, "the TRSC chunk of chapter %u", k->chapter);
    } else {
        snprintf(buf, n, "the chunk of edition %u, chapter %u", k->domain - 1, k->chapter);
    }
    return buf;
}

static lfac_rule_result cdat_chunk_len(ctx *c, char *d)
{
    char name[80];
    size_t i;

    if (!collect_chunks(c)) {
        return LFAC_RULE_FAIL;
    }
    for (i = 0; i < c->nchunks; i++) {
        if (c->chunks[i].comp_len > LFAC_CHUNK_LEN_CAP) {
            return fail(d, "%s has comp_len %u", chunk_name(&c->chunks[i], name, sizeof name),
                        c->chunks[i].comp_len);
        }
    }
    return LFAC_RULE_PASS;
}

static int by_offset(const void *a, const void *b)
{
    const cdesc *x = *(const cdesc *const *)a, *y = *(const cdesc *const *)b;
    return (x->off > y->off) - (x->off < y->off);
}

static lfac_rule_result cdat_chunk_bounds(ctx *c, char *d)
{
    const lfac_section *cdat = sect(c, LFAC_SECT_CDAT);
    const cdesc **order;
    lfac_rule_result r = LFAC_RULE_PASS;
    char name[80];
    uint64_t cursor, end;
    size_t i;

    if (!collect_chunks(c)) {
        return LFAC_RULE_FAIL;
    }
    if (cdat == NULL) {
        /* HDR-FLAGS-SECTIONS says whether CDAT should exist. This rule
         * only says that a descriptor has nowhere to point. */
        return c->nchunks == 0 ? LFAC_RULE_PASS
                               : fail(d, "there are chunk descriptors and no CDAT");
    }
    order = malloc((c->nchunks ? c->nchunks : 1) * sizeof *order);
    if (order == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    for (i = 0; i < c->nchunks; i++) {
        order[i] = &c->chunks[i];
    }
    qsort(order, c->nchunks, sizeof *order, by_offset);

    /* The chunks tile the body (A.12): the first starts at its first
     * byte, each later one at the first 8-byte boundary at or after the
     * end of the one before, and the body ends where the last one ends. */
    cursor = cdat->body_off;
    end = cdat->body_off + cdat->body_len;
    for (i = 0; i < c->nchunks && r == LFAC_RULE_PASS; i++) {
        const cdesc *k = order[i];
        const uint64_t want = cursor + lfac_pad8(cursor);
        uint8_t pad[8];

        chunk_name(k, name, sizeof name);
        if (k->off % 8 != 0) {
            r = fail(d, "%s is not 8-byte aligned", name);
        } else if (k->off < cdat->body_off || k->off > end) {
            r = fail(d, "%s starts outside CDAT's body", name);
        } else if (k->comp_len == 0) {
            r = fail(d, "%s has comp_len 0", name);
        } else if (k->comp_len > end - k->off) {
            r = fail(d, "%s runs past the end of CDAT's body", name);
        } else if (k->off < cursor) {
            r = fail(d, "%s overlaps the chunk before it", name);
        } else if (k->off != want) {
            r = fail(d, "%llu bytes before %s are in no chunk",
                     (unsigned long long)(k->off - want), name);
        } else {
            const size_t n = (size_t)(k->off - cursor);
            size_t j;
            if (n > 0 && !rd(c, cursor, pad, n)) {
                r = LFAC_RULE_FAIL;
                break;
            }
            for (j = 0; j < n; j++) {
                if (pad[j] != 0) {
                    r = fail(d, "the padding before %s is not zero", name);
                    break;
                }
            }
            cursor = k->off + k->comp_len;
        }
    }
    if (r == LFAC_RULE_PASS && cursor != end) {
        r = fail(d, "the last %llu bytes of CDAT's body are in no chunk",
                 (unsigned long long)(end - cursor));
    }
    free(order);
    return r;
}

static lfac_rule_result cdat_chunk_order(ctx *c, char *d)
{
    char name[80];
    size_t i;

    if (c->role == LFAC_ROLE_READER) {
        return LFAC_RULE_PASS; /* a reader accepts chunks in any order (A.12) */
    }
    /* The descriptors were gathered in A.12's order, so the offsets must
     * rise along the list. */
    for (i = 1; i < c->nchunks; i++) {
        if (c->chunks[i].off < c->chunks[i - 1].off) {
            return fail(d, "%s comes before a chunk it should follow",
                        chunk_name(&c->chunks[i], name, sizeof name));
        }
    }
    return LFAC_RULE_PASS;
}

/*
 * CHUNK-ENC-CONJUNCTION (A.8): chunk bodies are ciphertext iff sflags bit
 * 1 on the addressing section and header flag bit 0 are both set. It is
 * tested structurally, with no key: a cleartext chunk begins with the
 * zstd frame magic, 28 B5 2F FD.
 */
static lfac_rule_result chunk_enc_conjunction(ctx *c, char *d)
{
    static const uint8_t magic[4] = {0x28, 0xB5, 0x2F, 0xFD};
    char name[80];
    size_t i;

    for (i = 0; i < c->nchunks; i++) {
        const cdesc *k = &c->chunks[i];
        uint8_t head[4];
        int has_magic;

        /* CDAT-CHUNK-BOUNDS has passed, so the chunk is inside the file. */
        if (k->comp_len < 4) {
            has_magic = 0;
        } else {
            if (!rd(c, k->off, head, 4)) {
                return LFAC_RULE_FAIL;
            }
            has_magic = memcmp(head, magic, 4) == 0;
        }
        if (k->ciphertext && has_magic) {
            return fail(d, "%s should be ciphertext and begins with the zstd magic",
                        chunk_name(k, name, sizeof name));
        }
        if (!k->ciphertext && !has_magic) {
            return fail(d, "%s should be cleartext and does not begin with the zstd magic",
                        chunk_name(k, name, sizeof name));
        }
    }
    return LFAC_RULE_PASS;
}

/*
 * One pass over the contents of every chunk that can be read: the
 * cleartext ones, and the ciphertext ones whose key was supplied. It stops at the
 * first chunk that fails the frame, varint or stream checks, since each
 * of those blocks the checks after it (A.15's Needs column), and it
 * carries on past a UTF-8 or reserved-bit finding, which block nothing.
 */
static void scan_chunks(ctx *c)
{
    const size_t fn = sizeof c->frame_fail;
    char name[80];
    size_t i;

    if (c->scanned) {
        return;
    }
    c->scanned = 1;
    for (i = 0; i < c->nchunks; i++) {
        const cdesc *k = &c->chunks[i];
        uint8_t *comp, *raw = NULL;
        lfac_status st;

        lfac_cipher *cipher = k->ciphertext ? chapter_cipher(c, k->chapter) : NULL;

        if (k->ciphertext && cipher == NULL) {
            c->scan_ciphertext = 1; /* no key: this chunk cannot be read */
            continue;
        }
        chunk_name(k, name, sizeof name);
        comp = malloc(k->comp_len);
        if (comp == NULL) {
            c->io = LFAC_ERR_NOMEM;
            return;
        }
        if (!rd(c, k->off, comp, k->comp_len)) {
            free(comp);
            return;
        }
        if (cipher != NULL) {
            lfac_chunk_xor(cipher, c->hdr + 0x34, k->domain, k->chapter, 0, comp, k->comp_len);
        }
        st = lfac_chunk_decompress(comp, k->comp_len, k->raw_len, &raw);
        free(comp);
        if (st == LFAC_ERR_NOMEM) {
            c->io = st;
            return;
        }
        if (st != LFAC_OK) {
            snprintf(c->frame_fail, fn, "%s is not one zstd frame with no dictionary, a "
                     "window of at most 8 MiB and a content size of raw_len", name);
            return;
        }
        if (k->domain == 0) {
            lfac_transcript t;
            size_t j;
            st = lfac_span_stream_decode(raw, k->raw_len, c->trsc[4] == 0x02, &t);
            if (st == LFAC_OK) {
                for (j = 0; j < t.count && c->utf8_fail[0] == '\0'; j++) {
                    lfac_span text;
                    text.p = t.spans[j].text;
                    text.n = t.spans[j].text_len;
                    if (bad_text(text)) {
                        snprintf(c->utf8_fail, fn, "span %zu in %s is not valid UTF-8 or "
                                 "starts with a byte-order mark", j, name);
                    }
                }
                lfac_transcript_free(&t);
            }
        } else {
            lfac_anchor_list a;
            size_t j;
            st = lfac_anchor_stream_decode(raw, k->raw_len, &a);
            if (st == LFAC_OK) {
                for (j = 0; j < a.count; j++) {
                    lfac_span loc;
                    loc.p = a.anchors[j].locator;
                    loc.n = a.anchors[j].locator_len;
                    if ((a.anchors[j].aflags & 0xFCu) != 0 && c->flags_fail[0] == '\0') {
                        snprintf(c->flags_fail, fn, "reserved flag bits are set on anchor %zu "
                                 "in %s", j, name);
                    }
                    /* Only scheme 0x01's locators are text (A.9). */
                    if (k->scheme == 0x01 && bad_text(loc) && c->utf8_fail[0] == '\0') {
                        snprintf(c->utf8_fail, fn, "the locator of anchor %zu in %s is not "
                                 "valid UTF-8 or starts with a byte-order mark", j, name);
                    }
                }
                lfac_anchor_list_free(&a);
            }
        }
        free(raw);
        if (st == LFAC_ERR_NOMEM) {
            c->io = st;
            return;
        }
        if (st == LFAC_ERR_CHUNK_STREAM && k->domain != 0) {
            /* A.9's flag rules. */
            snprintf(c->stream_fail, fn, "%s has an anchor with both flags set, an AUDIO_ONLY "
                     "anchor with a locator, or a TEXT_ONLY anchor with a delta", name);
            return;
        }
        if (st != LFAC_OK) {
            /* A.1's varint bounds, a length that does not fit the bytes
             * remaining, or a word outside its span's text. */
            snprintf(c->varint_fail, fn, "%s: %s", name,
                     st == LFAC_ERR_CHUNK_STREAM ? "a word runs outside its span's text"
                     : st == LFAC_ERR_TRUNCATED ? "a length does not fit the bytes remaining"
                                                : lfac_status_str(st));
            return;
        }
    }
}

static lfac_rule_result chunk_result(ctx *c, char *d, const char *failure)
{
    const size_t dn = sizeof ((lfac_rule_report *)0)->detail;

    if (c->io != LFAC_OK) {
        return LFAC_RULE_FAIL;
    }
    if (failure[0] != '\0') {
        return fail(d, "%s", failure);
    }
    if (c->scan_ciphertext) {
        /* A.15: checked on ciphertext chunks only when keys are supplied. */
        snprintf(d, dn, "keys were not supplied: some chunks are ciphertext");
        return LFAC_RULE_NOT_EVALUATED;
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result chunk_zstd_frame(ctx *c, char *d)
{
    scan_chunks(c);
    return chunk_result(c, d, c->frame_fail);
}

static lfac_rule_result chunk_varint_bound(ctx *c, char *d)
{
    scan_chunks(c);
    return chunk_result(c, d, c->varint_fail);
}

static lfac_rule_result chunk_stream_valid(ctx *c, char *d)
{
    scan_chunks(c);
    return chunk_result(c, d, c->stream_fail);
}

/* ---- FOOT ------------------------------------------------------------------ */

static lfac_rule_result foot_records_tile(ctx *c, char *d)
{
    const lfac_section *foot = sect(c, LFAC_SECT_FOOT);
    unsigned seen = 0;
    size_t o = 0;

    if (foot == NULL) {
        return missing(d, "FOOT");
    }
    if (foot->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    c->foot_len = (size_t)foot->body_len;
    c->foot = malloc(c->foot_len + 1);
    if (c->foot == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    if (!rd(c, foot->body_off, c->foot, c->foot_len)) {
        return LFAC_RULE_FAIL;
    }

    for (;;) {
        rec r;
        rec *grown;

        if (c->foot_len - o < REC_HEADER_LEN) {
            c->nrecs = 0;
            return fail(d, "the record walk does not end on an end record");
        }
        r.rtag = c->foot[o];
        r.reserved = c->foot[o + 1];
        r.rlen = lfac_load_le32(c->foot + o + 2);
        r.body = o + REC_HEADER_LEN;
        if ((uint64_t)r.rlen > c->foot_len - r.body) {
            c->nrecs = 0;
            return fail(d, "record 0x%02x at %zu overruns the body", r.rtag, o);
        }
        if (r.rtag <= 0x06) {
            if (seen & (1u << r.rtag)) {
                c->nrecs = 0;
                return fail(d, "rtag 0x%02x repeats", r.rtag);
            }
            seen |= 1u << r.rtag;
        }
        grown = realloc(c->recs, (c->nrecs + 1) * sizeof *grown);
        if (grown == NULL) {
            c->io = LFAC_ERR_NOMEM;
            return LFAC_RULE_FAIL;
        }
        c->recs = grown;
        c->recs[c->nrecs++] = r;

        if (r.rtag == 0x00) {
            if (r.rlen != 24 || r.body + r.rlen != c->foot_len) {
                c->nrecs = 0;
                return fail(d, "the end record is not last with rlen 24");
            }
            return LFAC_RULE_PASS;
        }
        o = r.body + r.rlen;
    }
}

static lfac_rule_result foot_end_record(ctx *c, char *d)
{
    const lfac_section *foot = sect(c, LFAC_SECT_FOOT);
    uint8_t e[END_RECORD_LEN];

    if (foot == NULL) {
        return missing(d, "FOOT");
    }
    /* Checked from the end of the file and not through the record walk,
     * so that it stands when the walk does not. FOOT ends at the end of
     * the file (SECT-FRAMING-BOUNDS), so a record there ends at the last
     * byte. */
    if (foot->body_len < END_RECORD_LEN) {
        return fail(d, "FOOT is too short to hold an end record");
    }
    if (!rd(c, c->src->size - END_RECORD_LEN, e, sizeof e)) {
        return LFAC_RULE_FAIL;
    }
    if (e[0] != 0x00 || lfac_load_le32(e + 2) != 24) {
        return fail(d, "the last 30 bytes are not a record 0x00 with rlen 24");
    }
    if (memcmp(e + 6, "LFACEND.", 8) != 0) {
        return fail(d, "the trailer at EOF-24 is not LFACEND.");
    }
    if (lfac_load_le64(e + 14) != foot->offset) {
        return fail(d, "the offset field is %llu, FOOT is at %llu",
                    (unsigned long long)lfac_load_le64(e + 14),
                    (unsigned long long)foot->offset);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_hash(ctx *c, char *d)
{
    const lfac_section *foot = sect(c, LFAC_SECT_FOOT);
    uint8_t stored[8];
    uint64_t actual;
    const uint64_t end_rec = c->src->size - END_RECORD_LEN;
    lfac_status st;

    /* From FOOT's framing up to the first byte of the end record (A.13). */
    st = lfac_xxh64_source(c->src, foot->offset, end_rec - foot->offset, &actual);
    if (st != LFAC_OK) {
        c->io = st;
        return LFAC_RULE_FAIL;
    }
    if (!rd(c, c->src->size - 8, stored, sizeof stored)) {
        return LFAC_RULE_FAIL;
    }
    if (lfac_load_le64(stored) != actual) {
        return fail(d, "stored %016llx, computed %016llx",
                    (unsigned long long)lfac_load_le64(stored), (unsigned long long)actual);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_record_lengths(ctx *c, char *d)
{
    size_t i;
    for (i = 0; i < c->nrecs; i++) {
        const rec *r = &c->recs[i];
        const uint8_t *b = c->foot + r->body;
        uint64_t want;

        switch (r->rtag) {
        case 0x01:
            if (r->rlen < 2) {
                return fail(d, "record 0x01 is too short to hold its count");
            }
            want = 2u + 20u * (uint64_t)lfac_load_le16(b);
            break;
        case 0x02:
            if (r->rlen < 10) {
                return fail(d, "record 0x02 is too short to hold its count");
            }
            want = 10u + 12u * (uint64_t)lfac_load_le16(b + 8);
            break;
        case 0x05:
            want = 8;
            break;
        case 0x06:
            if (r->rlen < 8) {
                return fail(d, "record 0x06 is too short to hold its count");
            }
            want = 8u + 8u * (uint64_t)lfac_load_le32(b + 4);
            break;
        default:
            continue; /* 0x03 has its own rule; the rest have no fixed shape */
        }
        if ((uint64_t)r->rlen != want) {
            return fail(d, "record 0x%02x has rlen %u, its contents need %llu", r->rtag,
                        r->rlen, (unsigned long long)want);
        }
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_record_order(ctx *c, char *d)
{
    int prev = 0; /* rtags 0x01-0x06 ascending, then the others ascending */
    int in_others = 0;
    size_t i;

    if (c->role == LFAC_ROLE_READER) {
        return LFAC_RULE_PASS; /* a reader accepts any order (A.13) */
    }
    for (i = 0; i + 1 < c->nrecs; i++) { /* the end record is last by the tiling rule */
        int t = c->recs[i].rtag;
        int other = t > 0x06;
        if ((in_others && !other) || t < prev) {
            return fail(d, "record 0x%02x is out of order", (unsigned)t);
        }
        if (other && !in_others) {
            in_others = 1;
        }
        prev = t;
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_table_scope(ctx *c, char *d)
{
    const rec *t = find_rec(c, 0x01);
    const rec *s = find_rec(c, 0x02);
    const size_t n = sections_before_foot(c);
    size_t i;

    if (t == NULL || s == NULL) {
        return fail(d, "record 0x%02x is missing", t == NULL ? 0x01u : 0x02u);
    }
    /* FOOT-RECORD-LENGTHS has passed, so each count matches its rlen. */
    if (lfac_load_le16(c->foot + t->body) != n) {
        return fail(d, "record 0x01 lists %u sections, the walk found %zu",
                    lfac_load_le16(c->foot + t->body), n);
    }
    if (lfac_load_le16(c->foot + s->body + 8) != n) {
        return fail(d, "record 0x02 lists %u sections, the walk found %zu",
                    lfac_load_le16(c->foot + s->body + 8), n);
    }
    for (i = 0; i < n; i++) {
        const uint8_t *te = c->foot + t->body + 2 + 20 * i;
        const uint8_t *se = c->foot + s->body + 10 + 12 * i;
        const lfac_section *x = &c->secs[i];
        if (memcmp(te, x->tag, 4) != 0 || lfac_load_le64(te + 4) != x->offset ||
            lfac_load_le64(te + 12) != x->framed_len) {
            return fail(d, "record 0x01 entry %zu does not match the section walk", i);
        }
        if (memcmp(se, x->tag, 4) != 0) {
            return fail(d, "record 0x02 entry %zu does not match the section walk", i);
        }
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_file_hash(ctx *c, char *d)
{
    const rec *s = find_rec(c, 0x02);
    const lfac_section *foot = sect(c, LFAC_SECT_FOOT);
    uint64_t actual;
    lfac_status st = lfac_xxh64_source(c->src, 0, foot->offset, &actual);

    if (st != LFAC_OK) {
        c->io = st;
        return LFAC_RULE_FAIL;
    }
    if (lfac_load_le64(c->foot + s->body) != actual) {
        return fail(d, "stored %016llx, computed %016llx",
                    (unsigned long long)lfac_load_le64(c->foot + s->body),
                    (unsigned long long)actual);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_section_hash(ctx *c, char *d)
{
    const rec *s = find_rec(c, 0x02);
    const size_t n = sections_before_foot(c);
    size_t i;

    for (i = 0; i < n; i++) {
        const lfac_section *x = &c->secs[i];
        uint64_t actual;
        lfac_status st = lfac_xxh64_source(c->src, x->offset, x->framed_len, &actual);
        if (st != LFAC_OK) {
            c->io = st;
            return LFAC_RULE_FAIL;
        }
        if (lfac_load_le64(c->foot + s->body + 10 + 12 * i + 4) != actual) {
            return fail(d, "the hash of the section at %llu does not match",
                        (unsigned long long)x->offset);
        }
    }
    return LFAC_RULE_PASS;
}

static uint64_t ceil_div(uint64_t a, uint64_t b)
{
    return a / b + (a % b != 0);
}

static lfac_rule_result foot_waveform_count(ctx *c, char *d)
{
    const rec *w = find_rec(c, 0x03);
    unsigned interval;
    uint32_t count;
    uint64_t want;

    if (w == NULL) {
        return LFAC_RULE_PASS;
    }
    if (w->rlen < 6) {
        return fail(d, "record 0x03 is too short to hold interval and count");
    }
    interval = lfac_load_le16(c->foot + w->body);
    count = lfac_load_le32(c->foot + w->body + 2);
    if (interval < 1) {
        return fail(d, "interval is 0");
    }
    /* interval is in tenths of a second (A.13). */
    want = ceil_div(c->duration_ms, (uint64_t)interval * 100u);
    if (count != want) {
        return fail(d, "count is %u, duration_ms needs %llu", count, (unsigned long long)want);
    }
    if ((uint64_t)w->rlen != 6u + (uint64_t)count) {
        return fail(d, "rlen is %u for a count of %u", w->rlen, count);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_samples_range(ctx *c, char *d)
{
    const rec *r = find_rec(c, 0x05);
    const uint64_t n = c->n_records;
    uint64_t ts;

    if (r == NULL) {
        return LFAC_RULE_PASS;
    }
    ts = lfac_load_le64(c->foot + r->body);
    if (ts > n * 960u || (n > 0 && ts <= (n - 1) * 960u)) {
        return fail(d, "total_samples is %llu for %llu records", (unsigned long long)ts,
                    (unsigned long long)n);
    }
    if (ts < c->pre_skip) {
        return fail(d, "total_samples is %llu, below pre_skip %u", (unsigned long long)ts,
                    c->pre_skip);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_samples_duration(ctx *c, char *d)
{
    const rec *r = find_rec(c, 0x05);
    uint64_t ts;

    if (r == NULL) {
        return LFAC_RULE_PASS;
    }
    ts = lfac_load_le64(c->foot + r->body);
    if (c->duration_ms != ceil_div(ts, 48)) {
        return fail(d, "duration_ms is %llu, total_samples needs %llu",
                    (unsigned long long)c->duration_ms, (unsigned long long)ceil_div(ts, 48));
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result foot_pausemap_order(ctx *c, char *d)
{
    const rec *r = find_rec(c, 0x06);
    const uint8_t *b;
    unsigned min_pause;
    uint32_t count, i;
    uint64_t prev_end = 0;

    if (r == NULL) {
        return LFAC_RULE_PASS;
    }
    b = c->foot + r->body;
    min_pause = lfac_load_le16(b);
    count = lfac_load_le32(b + 4);
    for (i = 0; i < count; i++) {
        uint64_t start = lfac_load_le32(b + 8 + 8 * (size_t)i);
        uint64_t dur = lfac_load_le32(b + 12 + 8 * (size_t)i);
        if (start < prev_end) {
            return fail(d, "entry %u is unsorted or overlaps the one before", i);
        }
        if (start + dur > c->duration_ms) {
            return fail(d, "entry %u runs past duration_ms", i);
        }
        if (dur < min_pause) {
            return fail(d, "entry %u is shorter than min_pause_ms", i);
        }
        prev_end = start + dur;
    }
    return LFAC_RULE_PASS;
}

/* ---- META ------------------------------------------------------------------ */

/* Returns 1 with the body loaded, 0 if META is absent, -1 on a tool error. */
static int load_meta(ctx *c)
{
    const lfac_section *s = sect(c, LFAC_SECT_META);
    if (s == NULL) {
        return 0;
    }
    if (c->meta_loaded) {
        return 1;
    }
    if (s->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return -1;
    }
    c->meta = malloc((size_t)s->body_len + 1);
    if (c->meta == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return -1;
    }
    if (!rd(c, s->body_off, c->meta, (size_t)s->body_len)) {
        return -1;
    }
    c->meta_len = (size_t)s->body_len;
    c->meta_loaded = 1;
    return 1;
}

static lfac_rule_result meta_wellformed(ctx *c, char *d)
{
    unsigned tags;
    int have = load_meta(c);
    if (have == 0) {
        return missing(d, "META");
    }
    if (have < 0) {
        return LFAC_RULE_FAIL;
    }
    if (lfac_meta_wellformed(c->meta, c->meta_len, &tags) != LFAC_OK) {
        return fail(d, "the body is not exactly one well-formed CBOR map with text keys");
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result meta_cbor_deterministic(ctx *c, char *d)
{
    lfac_buf canon = {0};
    lfac_status st = lfac_meta_canonical(c->meta, c->meta_len, &canon);
    lfac_rule_result r = LFAC_RULE_PASS;

    if (st == LFAC_ERR_NOMEM) {
        c->io = st;
        r = LFAC_RULE_FAIL;
    } else if (st != LFAC_OK) {
        r = fail(d, "a map key appears more than once");
    } else if (canon.len != c->meta_len || memcmp(canon.p, c->meta, canon.len) != 0) {
        /* A.15: re-encoding the parsed map reproduces the original bytes. */
        r = fail(d, "re-encoding the map gives %zu bytes that differ from the %zu stored",
                 canon.len, c->meta_len);
    }
    lfac_buf_free(&canon);
    return r;
}

static lfac_rule_result meta_body_cap(ctx *c, char *d)
{
    const lfac_section *s = sect(c, LFAC_SECT_META);
    lfac_span thumb;

    /* By part. The body length needs nothing but the section. */
    if (s == NULL) {
        return missing(d, "META");
    }
    if (s->body_len > LFAC_META_BODY_CAP) {
        return fail(d, "the encoded body is %llu bytes", (unsigned long long)s->body_len);
    }
    /* cover_thumb needs META-WELLFORMED. */
    if (c->rep->rules[R_META_WELLFORMED].result != LFAC_RULE_PASS) {
        snprintf(d, sizeof ((lfac_rule_report *)0)->detail, "parts not evaluated: cover_thumb");
        return LFAC_RULE_PASS;
    }
    if (lfac_meta_find(c->meta, c->meta_len, "cover_thumb", &thumb)) {
        lfac_buf canon = {0};
        lfac_cbor_item it;
        size_t pos = 0;
        /* Deterministic form gives the string's total length even when it
         * was written in chunks. */
        if (lfac_cbor_canonical(thumb.p, thumb.n, &pos, &canon) == LFAC_OK && !canon.failed &&
            lfac_cbor_read_head(canon.p, canon.len, 0, &it) == LFAC_OK && it.major == 2 &&
            it.arg > LFAC_COVER_THUMB_CAP) {
            lfac_buf_free(&canon);
            return fail(d, "cover_thumb is %llu bytes", (unsigned long long)it.arg);
        }
        lfac_buf_free(&canon);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result meta_keys_valid(ctx *c, char *d)
{
    lfac_meta m;
    void *storage = NULL;
    unsigned tags = 0;
    lfac_status st;

    lfac_meta_wellformed(c->meta, c->meta_len, &tags);
    if (tags != 0) {
        return fail(d, "the map holds %u CBOR tag(s)", tags);
    }
    st = lfac_meta_decode(c->meta, c->meta_len, &m, &storage);
    lfac_meta_free(&m, storage);
    if (st == LFAC_ERR_NOMEM) {
        c->io = st;
        return LFAC_RULE_FAIL;
    }
    if (st == LFAC_ERR_META_TYPE) {
        return fail(d, "a recognized key does not have the type A.5 states");
    }
    /* A repeated key is META-CBOR-DETERMINISTIC's failure, not this one. */
    return LFAC_RULE_PASS;
}

static lfac_rule_result meta_cover_ref(ctx *c, char *d)
{
    const rec *art = find_rec(c, 0x04);
    lfac_span raw;
    int has_ref = lfac_meta_find(c->meta, c->meta_len, "cover_ref", &raw);
    lfac_meta m;
    void *storage = NULL;
    lfac_rule_result r = LFAC_RULE_PASS;
    uint64_t h;
    int k;

    if (!has_ref && art == NULL) {
        return LFAC_RULE_PASS;
    }
    if (has_ref != (art != NULL)) {
        return fail(d, "cover_ref is %s and FOOT record 0x04 is %s",
                    has_ref ? "present" : "absent", art ? "present" : "absent");
    }
    if (lfac_meta_decode(c->meta, c->meta_len, &m, &storage) != LFAC_OK ||
        !(m.present & LFAC_META_COVER_REF)) {
        lfac_meta_free(&m, storage);
        return fail(d, "cover_ref cannot be read");
    }
    h = lfac_xxh64(c->foot + art->body, art->rlen);
    if (m.cover_len != art->rlen) {
        r = fail(d, "cover_ref.len is %llu, record 0x04 holds %u bytes",
                 (unsigned long long)m.cover_len, art->rlen);
    }
    /* hash is xxHash64 in canonical big-endian form (A.1). */
    for (k = 0; k < 8 && r == LFAC_RULE_PASS; k++) {
        if (m.cover_hash[k] != (uint8_t)(h >> (8 * (7 - k)))) {
            r = fail(d, "cover_ref.hash does not match record 0x04");
        }
    }
    lfac_meta_free(&m, storage);
    return r;
}

/* ---- PROT ------------------------------------------------------------------ */

static lfac_rule_result prot_fields_valid(ctx *c, char *d)
{
    const lfac_section *s = sect(c, LFAC_SECT_PROT);
    unsigned scheme, gran, sub, keys;

    if (s == NULL) {
        return missing(d, "PROT");
    }
    if (s->body_len < 8) {
        return fail(d, "PROT body is %llu bytes, shorter than its fixed part",
                    (unsigned long long)s->body_len);
    }
    if (s->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    c->prot = malloc((size_t)s->body_len + 1);
    if (c->prot == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    if (!rd(c, s->body_off, c->prot, (size_t)s->body_len)) {
        return LFAC_RULE_FAIL;
    }
    c->prot_len = (size_t)s->body_len;

    scheme = c->prot[0];
    gran = c->prot[1];
    sub = lfac_load_le16(c->prot + 2);
    keys = lfac_load_le16(c->prot + 4);
    if (scheme > 0x02) {
        return fail(d, "scheme is 0x%02x", scheme);
    }
    if (gran > 0x01) {
        return fail(d, "key_granularity is 0x%02x", gran);
    }
    if (scheme == 0x02 ? sub < 16 : sub != 0) {
        return fail(d, "subsample_enc_len is %u under scheme 0x%02x", sub, scheme);
    }
    if (s->body_len != 8u + 16u * (uint64_t)keys) {
        return fail(d, "body_len is %llu for key_count %u", (unsigned long long)s->body_len,
                    keys);
    }
    return LFAC_RULE_PASS;
}

/* CHAP.chapter_count, read directly so that rules which do not need
 * CHAP-RECORDS-VALID can still use it.
 * Returns 0 if CHAP is absent or too short to hold it. */
static int chapter_count(ctx *c, uint32_t *out)
{
    const lfac_section *chap = sect(c, LFAC_SECT_CHAP);
    uint8_t cc[4];
    if (chap == NULL || chap->body_len < 4 || !rd(c, chap->body_off, cc, sizeof cc)) {
        return 0;
    }
    *out = lfac_load_le32(cc);
    return 1;
}

static lfac_rule_result prot_keycount(ctx *c, char *d)
{
    unsigned keys = lfac_load_le16(c->prot + 4);
    uint32_t chapters;

    if (c->prot[1] == 0x00) {
        return keys == 1 ? LFAC_RULE_PASS
                         : fail(d, "key_count is %u under per-title granularity", keys);
    }
    if (sect(c, LFAC_SECT_CHAP) == NULL) {
        return missing(d, "CHAP");
    }
    if (!chapter_count(c, &chapters)) {
        return fail(d, "CHAP is too short to hold chapter_count");
    }
    if (keys != chapters) {
        return fail(d, "key_count is %u, CHAP has %u chapters", keys, chapters);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result prot_scheme_flag(ctx *c, char *d)
{
    const int encrypted = (c->flags & LFAC_FLAG_ENCRYPTED) != 0;
    size_t i;

    if ((c->prot[0] != 0x00) != encrypted) {
        return fail(d, "scheme is 0x%02x and header flag bit 0 is %s", c->prot[0],
                    encrypted ? "set" : "clear");
    }
    if (c->prot[0] != 0x00) {
        return LFAC_RULE_PASS;
    }
    /* Unprotected: nonce, subsample_enc_len and every key ID are zero. */
    for (i = 0; i < 8; i++) {
        if (c->hdr[0x34 + i] != 0) {
            return fail(d, "enc_nonce is not zero in an unprotected file");
        }
    }
    if (lfac_load_le16(c->prot + 2) != 0) {
        return fail(d, "subsample_enc_len is not zero in an unprotected file");
    }
    for (i = 8; i < c->prot_len; i++) {
        if (c->prot[i] != 0) {
            return fail(d, "a key ID is not zero in an unprotected file");
        }
    }
    return LFAC_RULE_PASS;
}

/* ---- CHAP and SEEK --------------------------------------------------------- */

static lfac_rule_result chap_records_valid(ctx *c, char *d)
{
    const lfac_section *s = sect(c, LFAC_SECT_CHAP);
    uint64_t last_at_depth[256], prev = 0;
    int depth_seen[256] = {0};
    uint32_t count;
    size_t o, i;

    if (s == NULL) {
        return missing(d, "CHAP");
    }
    if (s->body_len < 4) {
        return fail(d, "CHAP is too short to hold chapter_count");
    }
    if (s->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    c->chap_len = (size_t)s->body_len;
    c->chap = malloc(c->chap_len + 1);
    if (c->chap == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    if (!rd(c, s->body_off, c->chap, c->chap_len)) {
        return LFAC_RULE_FAIL;
    }
    count = lfac_load_le32(c->chap);
    if (count == 0) {
        return fail(d, "chapter_count is 0");
    }
    /* Each record is at least 16 bytes: a count the body cannot hold is
     * refused before it sizes anything. */
    if (count > (c->chap_len - 4) / 16) {
        return fail(d, "chapter_count %u does not fit the body", count);
    }
    c->chaps = malloc((size_t)count * sizeof *c->chaps);
    if (c->chaps == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }

    o = 4;
    for (i = 0; i < count; i++) {
        chap_rec *r = &c->chaps[i];
        if (c->chap_len - o < 16) {
            return fail(d, "record %zu runs past the body", i);
        }
        r->start_ms = lfac_load_le64(c->chap + o);
        r->seek_entry = lfac_load_le32(c->chap + o + 8);
        r->depth = c->chap[o + 12];
        r->reserved = c->chap[o + 13];
        r->title_len = lfac_load_le16(c->chap + o + 14);
        r->title = o + 16;
        if (c->chap_len - r->title < r->title_len) {
            return fail(d, "title of record %zu runs past the body", i);
        }
        o = r->title + r->title_len;
    }
    if (o != c->chap_len) {
        return fail(d, "%zu bytes are left after the last record", c->chap_len - o);
    }

    if (c->chaps[0].start_ms != 0) {
        return fail(d, "record 0 has start_ms %llu", (unsigned long long)c->chaps[0].start_ms);
    }
    for (i = 0; i < count; i++) {
        const chap_rec *r = &c->chaps[i];
        /* A chapter cannot start at or after the end of the program. */
        if (r->start_ms >= c->duration_ms) {
            return fail(d, "record %zu starts at %llu, duration_ms is %llu", i,
                        (unsigned long long)r->start_ms, (unsigned long long)c->duration_ms);
        }
        if (r->start_ms < prev) {
            return fail(d, "record %zu is out of order", i);
        }
        /* Starts never decrease, so an equal start at one depth can only
         * be the latest record of that depth. */
        if (depth_seen[r->depth] && last_at_depth[r->depth] == r->start_ms) {
            return fail(d, "record %zu repeats a start at depth %u", i, r->depth);
        }
        if (r->depth > 0 && !depth_seen[r->depth - 1]) {
            return fail(d, "record %zu has depth %u with no earlier record of depth %u", i,
                        r->depth, r->depth - 1);
        }
        depth_seen[r->depth] = 1;
        last_at_depth[r->depth] = r->start_ms;
        prev = r->start_ms;
    }
    c->nchaps = count;
    return LFAC_RULE_PASS;
}

static lfac_rule_result seek_quantum_valid(ctx *c, char *d)
{
    const lfac_section *s = sect(c, LFAC_SECT_SEEK);

    if (s == NULL) {
        return missing(d, "SEEK");
    }
    if (s->body_len < 8) {
        return fail(d, "SEEK is too short to hold quantum_ms and entry_count");
    }
    if (s->body_len > SIZE_MAX - 1) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    c->seek_len = (size_t)s->body_len;
    c->seek = malloc(c->seek_len + 1);
    if (c->seek == NULL) {
        c->io = LFAC_ERR_NOMEM;
        return LFAC_RULE_FAIL;
    }
    if (!rd(c, s->body_off, c->seek, c->seek_len)) {
        return LFAC_RULE_FAIL;
    }
    c->quantum_ms = lfac_load_le32(c->seek);
    if (c->quantum_ms < 20 || c->quantum_ms % 20 != 0) {
        return fail(d, "quantum_ms is %u", c->quantum_ms);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result seek_body_consistent(ctx *c, char *d)
{
    const uint64_t count = lfac_load_le32(c->seek + 4);
    const uint64_t want = c->duration_ms / c->quantum_ms + 1;

    if (count != want) {
        return fail(d, "entry_count is %llu, duration_ms and quantum_ms give %llu",
                    (unsigned long long)count, (unsigned long long)want);
    }
    if ((uint64_t)c->seek_len != 8 + 12 * count) {
        return fail(d, "body_len is %zu for %llu entries", c->seek_len,
                    (unsigned long long)count);
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result seek_pktoff_bounds(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    const uint32_t count = lfac_load_le32(c->seek + 4);
    uint32_t i;

    /* The rule compares against AUDI.body_len, so with AUDI missing there
     * is nothing to compare against. A.15 does not list AUDI among the
     * sections this rule reads directly, so this is this checker's
     * reading: not evaluated, naming the missing section. */
    if (audi == NULL) {
        return missing(d, "AUDI");
    }
    if (lfac_load_le64(c->seek + 8) != 0) {
        return fail(d, "entries[0].pkt_off is not 0");
    }
    for (i = 0; i < count; i++) {
        const uint64_t off = lfac_load_le64(c->seek + 8 + 12 * (size_t)i);
        if (off >= audi->body_len) {
            return fail(d, "entry %u has pkt_off %llu, AUDI body_len is %llu", i,
                        (unsigned long long)off, (unsigned long long)audi->body_len);
        }
    }
    return LFAC_RULE_PASS;
}

static lfac_rule_result chap_seek_entry(ctx *c, char *d)
{
    size_t i;
    for (i = 0; i < c->nchaps; i++) {
        const uint64_t want = c->chaps[i].start_ms / c->quantum_ms;
        if (c->chaps[i].seek_entry != want) {
            return fail(d, "record %zu has seek_entry %u, start_ms and quantum_ms give %llu",
                        i, c->chaps[i].seek_entry, (unsigned long long)want);
        }
    }
    return LFAC_RULE_PASS;
}

/*
 * SEEK-ENTRY-EXACT: every entry against A.11's formulas, recomputed here
 * from duration_ms, quantum_ms, CHAP and the record lengths. This does not
 * call the writer's builder, so the two are separate statements of the
 * same formulas.
 */
static lfac_rule_result seek_entry_exact(ctx *c, char *d)
{
    const lfac_section *audi = sect(c, LFAC_SECT_AUDI);
    const uint32_t count = lfac_load_le32(c->seek + 4);
    const uint64_t n = c->n_records;
    lfac_audi_cursor cur;
    lfac_rule_result r = LFAC_RULE_PASS;
    size_t k = 0;
    uint32_t i;
    lfac_status st;

    if (n == 0) {
        return fail(d, "AUDI has no records");
    }
    st = lfac_audi_cursor_open(&cur, c->src, audi->body_off, audi->body_len);
    if (st != LFAC_OK) {
        c->io = st;
        return LFAC_RULE_FAIL;
    }
    for (i = 0; i < count && r == LFAC_RULE_PASS; i++) {
        const uint8_t *e = c->seek + 8 + 12 * (size_t)i;
        const uint64_t nominal_ms = (uint64_t)i * c->quantum_ms;
        const uint64_t L = nominal_ms / 20;            /* nominal packet index */
        const uint64_t T = L < n - 1 ? L : n - 1;      /* the packet the entry targets */
        uint64_t P, D, want_off;
        int64_t want_adjust;

        while (k + 1 < c->nchaps && c->chaps[k + 1].start_ms <= nominal_ms) {
            k++;
        }
        P = c->chaps[k].start_ms / 20;                 /* first packet of the chapter */
        D = T >= 4 ? T - 4 : 0;
        if (D < P) {
            D = P;
        }
        st = lfac_audi_cursor_to(&cur, D, &want_off);
        if (st != LFAC_OK) {
            c->io = st; /* cannot happen: AUDI-RECORDS-TILE has passed */
            r = LFAC_RULE_FAIL;
            break;
        }
        want_adjust = (int64_t)(D * 20) - (int64_t)nominal_ms;
        if (lfac_load_le64(e) != want_off) {
            r = fail(d, "entry %u has pkt_off %llu, expected %llu (record %llu)", i,
                     (unsigned long long)lfac_load_le64(e), (unsigned long long)want_off,
                     (unsigned long long)D);
        } else if ((int16_t)lfac_load_le16(e + 8) != want_adjust) {
            r = fail(d, "entry %u has ts_adjust_ms %d, expected %lld", i,
                     (int)(int16_t)lfac_load_le16(e + 8), (long long)want_adjust);
        } else if (e[10] != L - D) {
            r = fail(d, "entry %u has pre_roll %u, expected %llu", i, e[10],
                     (unsigned long long)(L - D));
        }
    }
    lfac_audi_cursor_close(&cur);
    return r;
}

/* ---- TEXT-UTF8, by part ---------------------------------------------------- */

static lfac_rule_result text_utf8(ctx *c, char *d)
{
    char skipped[120] = "";
    int evaluated = 0;

    /* META text values. Needs META-WELLFORMED. */
    if (sect(c, LFAC_SECT_META) != NULL &&
        c->rep->rules[R_META_WELLFORMED].result == LFAC_RULE_PASS) {
        int ok = lfac_meta_text_valid(c->meta, c->meta_len);
        if (ok < 0) {
            c->io = LFAC_ERR_NOMEM;
            return LFAC_RULE_FAIL;
        }
        if (!ok) {
            return fail(d, "a META text value is not valid UTF-8 or starts with a "
                           "byte-order mark");
        }
        evaluated = 1;
    } else {
        strcat(skipped, " META");
    }

    /* Chapter titles. Needs CHAP-RECORDS-VALID. */
    if (sect(c, LFAC_SECT_CHAP) != NULL) {
        if (c->rep->rules[R_CHAP_RECORDS_VALID].result == LFAC_RULE_PASS) {
            size_t i;
            for (i = 0; i < c->nchaps; i++) {
                lfac_span t;
                t.p = c->chap + c->chaps[i].title;
                t.n = c->chaps[i].title_len;
                if (bad_text(t)) {
                    return fail(d, "the title of chapter %zu is not valid UTF-8 or starts "
                                   "with a byte-order mark", i);
                }
            }
            evaluated = 1;
        } else {
            strcat(skipped, " CHAP");
        }
    }

    /* edition_id. Needs SYNC-DESCRIPTOR-WALK. */
    if (sect(c, LFAC_SECT_SYNC) != NULL) {
        if (c->rep->rules[R_SYNC_DESCRIPTOR_WALK].result == LFAC_RULE_PASS) {
            size_t count = lfac_load_le16(c->sync), e, o = 8;
            for (e = 0; e < count; e++) {
                lfac_span id;
                id.n = lfac_load_le16(c->sync + o + 2);
                id.p = c->sync + o + 36;
                if (bad_text(id)) {
                    return fail(d, "edition_id of descriptor %zu is not valid UTF-8", e);
                }
                o += 36 + id.n;
                o += 4 + 16 * (size_t)lfac_load_le32(c->sync + o);
            }
            evaluated = 1;
        } else {
            strcat(skipped, " SYNC");
        }
    }
    /* Span text, and the locators of scheme 0x01, in chunks that can be
     * read. Needs CHUNK-STREAM-VALID. */
    if (sect(c, LFAC_SECT_TRSC) != NULL || sect(c, LFAC_SECT_SYNC) != NULL) {
        if (c->rep->rules[R_CHUNK_STREAM_VALID].result == LFAC_RULE_PASS) {
            if (c->utf8_fail[0] != '\0') {
                return fail(d, "%s", c->utf8_fail);
            }
            evaluated = 1;
        } else {
            strcat(skipped, " chunks");
        }
    }
    if (!evaluated) {
        snprintf(d, sizeof ((lfac_rule_report *)0)->detail,
                 "no part could be evaluated:%s", skipped);
        return LFAC_RULE_NOT_EVALUATED;
    }
    if (skipped[0] != '\0') {
        snprintf(d, sizeof ((lfac_rule_report *)0)->detail, "parts not evaluated:%s", skipped);
    }
    return LFAC_RULE_PASS;
}

/* ---- RESERVED-ZERO, by part ---------------------------------------------- */

static int passed(const ctx *c, int rule)
{
    return c->rep->rules[rule].result == LFAC_RULE_PASS;
}

static int footer_sound(const ctx *c)
{
    return passed(c, R_FOOT_RECORDS_TILE) && passed(c, R_FOOT_END_RECORD) &&
           passed(c, R_FOOT_HASH);
}

static lfac_rule_result reserved_zero(ctx *c, char *d)
{
    char skipped[120] = "";
    size_t i;

    if (c->role == LFAC_ROLE_READER) {
        return LFAC_RULE_PASS; /* a reader ignores reserved fields (A.1) */
    }
    /* Header flag bits 4-15. Bit 2 has its own rule. Needs nothing. */
    if ((c->flags & 0xFFF0u) != 0) {
        return fail(d, "reserved header flag bits are set: 0x%04x", c->flags & 0xFFF0u);
    }
    /* Section framing: sflags bits 2-31. Bit 0 has its own rule. */
    if (passed(c, R_SECT_FRAMING_BOUNDS)) {
        for (i = 0; i < c->nsec; i++) {
            if ((c->secs[i].sflags & ~3u) != 0) {
                return fail(d, "reserved sflags bits are set on the section at %llu",
                            (unsigned long long)c->secs[i].offset);
            }
        }
    } else {
        strcat(skipped, " framing");
    }
    /* SYNC: the 6 bytes after edition_count. Needs SYNC-DESCRIPTOR-WALK. */
    if (sect(c, LFAC_SECT_SYNC) != NULL) {
        if (passed(c, R_SYNC_DESCRIPTOR_WALK)) {
            for (i = 2; i < 8; i++) {
                if (c->sync[i] != 0) {
                    return fail(d, "reserved bytes in SYNC's head are not zero");
                }
            }
        } else {
            strcat(skipped, " SYNC");
        }
    }
    /* Footer records: the reserved byte of each record header, and the
     * reserved u16 of the pause map. Needs the footer and
     * FOOT-RECORD-LENGTHS. */
    if (sect(c, LFAC_SECT_FOOT) != NULL) {
        if (footer_sound(c) && passed(c, R_FOOT_RECORD_LENGTHS)) {
            const rec *p = find_rec(c, 0x06);
            for (i = 0; i < c->nrecs; i++) {
                if (c->recs[i].reserved != 0) {
                    return fail(d, "reserved byte of footer record 0x%02x is not zero",
                                c->recs[i].rtag);
                }
            }
            if (p != NULL && lfac_load_le16(c->foot + p->body + 2) != 0) {
                return fail(d, "reserved field of the pause map is not zero");
            }
        } else {
            strcat(skipped, " footer");
        }
    }
    /* PROT: the 2 bytes at +6. Needs nothing but the section (A.15). */
    if (c->prot != NULL && c->prot_len >= 8 && lfac_load_le16(c->prot + 6) != 0) {
        return fail(d, "reserved bytes in PROT are not zero");
    }
    /* CHAP: the reserved byte of each record. Needs CHAP-RECORDS-VALID. */
    if (sect(c, LFAC_SECT_CHAP) != NULL) {
        if (passed(c, R_CHAP_RECORDS_VALID)) {
            for (i = 0; i < c->nchaps; i++) {
                if (c->chaps[i].reserved != 0) {
                    return fail(d, "reserved byte of chapter %zu is not zero", i);
                }
            }
        } else {
            strcat(skipped, " CHAP");
        }
    }
    /* SEEK: the reserved byte of each entry. Needs SEEK-BODY-CONSISTENT. */
    if (sect(c, LFAC_SECT_SEEK) != NULL) {
        if (passed(c, R_SEEK_BODY_CONSISTENT)) {
            const uint32_t count = lfac_load_le32(c->seek + 4);
            for (i = 0; i < count; i++) {
                if (c->seek[8 + 12 * i + 11] != 0) {
                    return fail(d, "reserved byte of seek entry %zu is not zero", i);
                }
            }
        } else {
            strcat(skipped, " SEEK");
        }
    }
    /* TRSC: the 3 bytes after granularity. Needs TRSC-DIR-VALID. */
    if (sect(c, LFAC_SECT_TRSC) != NULL) {
        if (passed(c, R_TRSC_DIR_VALID)) {
            if (c->trsc[5] != 0 || c->trsc[6] != 0 || c->trsc[7] != 0) {
                return fail(d, "reserved bytes in TRSC's head are not zero");
            }
        } else {
            strcat(skipped, " TRSC");
        }
    }
    /* Anchor flags, bits 2 to 7. Needs CHUNK-STREAM-VALID. */
    if (sect(c, LFAC_SECT_SYNC) != NULL) {
        if (passed(c, R_CHUNK_STREAM_VALID)) {
            if (c->flags_fail[0] != '\0') {
                return fail(d, "%s", c->flags_fail);
            }
        } else {
            strcat(skipped, " anchors");
        }
    }
    if (skipped[0] != '\0') {
        snprintf(d, sizeof ((lfac_rule_report *)0)->detail, "parts not evaluated:%s", skipped);
    }
    return LFAC_RULE_PASS;
}

/* ---- the rule table ------------------------------------------------------ */

#define F NEEDS_FRAMING
#define FT (NEEDS_FRAMING | NEEDS_FOOTER)

static const rule_def rules[LFAC_RULE_COUNT] = {
    [R_HDR_MAGIC_VERSION] = {"HDR-MAGIC-VERSION", hdr_magic_version, 0, 0, {0}},
    [R_HDR_CRC_VARIANT] = {"HDR-CRC-VARIANT", hdr_crc_variant, 0, 0, {0}},
    [R_HDR_CODEC_CHANNELS] = {"HDR-CODEC-CHANNELS", hdr_codec_channels, 0, 0, {0}},
    [R_HDR_FLAG_RESERVED] = {"HDR-FLAG-RESERVED", hdr_flag_reserved, 0, 0, {0}},
    [R_HDR_PRESKIP_LATTICE] = {"HDR-PRESKIP-LATTICE", hdr_preskip_lattice, 0, 0, {0}},
    [R_HDR_CORE_BOUND] = {"HDR-CORE-BOUND", hdr_core_bound, 0, 0, {0}},
    [R_SECT_FRAMING_BOUNDS] = {"SECT-FRAMING-BOUNDS", sect_framing_bounds, 0, 0, {0}},
    [R_HDR_OFFSETS] = {"HDR-OFFSETS", hdr_offsets, F, 0, {0}},
    [R_HDR_FLAGS_SECTIONS] = {"HDR-FLAGS-SECTIONS", hdr_flags_sections, F, 0, {0}},
    [R_SECT_ORDER] = {"SECT-ORDER", sect_order, F, 0, {0}},
    [R_SECT_ALIGN] = {"SECT-ALIGN", sect_align, F, 0, {0}},
    [R_SECT_SFLAGS_COMPRESS] = {"SECT-SFLAGS-COMPRESS", sect_sflags_compress, F, 0, {0}},
    [R_PROT_SFLAGS_SECTION] = {"PROT-SFLAGS-SECTION", prot_sflags_section, F, 0, {0}},
    [R_META_WELLFORMED] = {"META-WELLFORMED", meta_wellformed, F, 0, {0}},
    [R_META_CBOR_DETERMINISTIC] = {"META-CBOR-DETERMINISTIC", meta_cbor_deterministic, F, 1, {R_META_WELLFORMED}},
    [R_META_BODY_CAP] = {"META-BODY-CAP", meta_body_cap, F, 0, {0}},
    [R_META_KEYS_VALID] = {"META-KEYS-VALID", meta_keys_valid, F, 1, {R_META_WELLFORMED}},
    [R_PROT_FIELDS_VALID] = {"PROT-FIELDS-VALID", prot_fields_valid, F, 0, {0}},
    [R_CHAP_RECORDS_VALID] = {"CHAP-RECORDS-VALID", chap_records_valid, F, 0, {0}},
    [R_PROT_KEYCOUNT] = {"PROT-KEYCOUNT", prot_keycount, F, 2,
                         {R_PROT_FIELDS_VALID, R_CHAP_RECORDS_VALID}},
    [R_PROT_SCHEME_FLAG] = {"PROT-SCHEME-FLAG", prot_scheme_flag, F, 1, {R_PROT_FIELDS_VALID}},
    [R_AUDI_RECORDS_TILE] = {"AUDI-RECORDS-TILE", audi_records_tile, F, 0, {0}},
    [R_AUDI_PLEN_NONZERO] = {"AUDI-PLEN-NONZERO", audi_plen_nonzero, F, 0, {0}},
    [R_HDR_DURATION_RECORDS] = {"HDR-DURATION-RECORDS", hdr_duration_records, F, 1,
                                {R_AUDI_RECORDS_TILE}},
    [R_AUDI_FRAME_DURATION] = {"AUDI-FRAME-DURATION", audi_frame_duration, F, 1, {R_AUDI_RECORDS_TILE}},
    [R_SEEK_QUANTUM_VALID] = {"SEEK-QUANTUM-VALID", seek_quantum_valid, F, 0, {0}},
    [R_SEEK_BODY_CONSISTENT] = {"SEEK-BODY-CONSISTENT", seek_body_consistent, F, 1, {R_SEEK_QUANTUM_VALID}},
    [R_SEEK_ENTRY_EXACT] = {"SEEK-ENTRY-EXACT", seek_entry_exact, F, 3,
                            {R_SEEK_BODY_CONSISTENT, R_AUDI_RECORDS_TILE,
                             R_CHAP_RECORDS_VALID}},
    [R_SEEK_PKTOFF_BOUNDS] = {"SEEK-PKTOFF-BOUNDS", seek_pktoff_bounds, F, 1, {R_SEEK_BODY_CONSISTENT}},
    [R_CHAP_SEEK_ENTRY] = {"CHAP-SEEK-ENTRY", chap_seek_entry, F, 2,
                           {R_CHAP_RECORDS_VALID, R_SEEK_QUANTUM_VALID}},
    [R_TRSC_DIR_VALID] = {"TRSC-DIR-VALID", trsc_dir_valid, F, 1, {R_CHAP_RECORDS_VALID}},
    [R_SYNC_EDITION_COUNT] = {"SYNC-EDITION-COUNT", sync_edition_count, F, 0, {0}},
    [R_SYNC_DESCRIPTOR_WALK] = {"SYNC-DESCRIPTOR-WALK", sync_descriptor_walk, F, 1,
                                {R_CHAP_RECORDS_VALID}},
    [R_CDAT_CHUNK_LEN] = {"CDAT-CHUNK-LEN", cdat_chunk_len, F, 2,
                          {R_TRSC_DIR_VALID, R_SYNC_DESCRIPTOR_WALK}},
    [R_CDAT_CHUNK_BOUNDS] = {"CDAT-CHUNK-BOUNDS", cdat_chunk_bounds, F, 2,
                             {R_TRSC_DIR_VALID, R_SYNC_DESCRIPTOR_WALK}},
    [R_CDAT_CHUNK_ORDER] = {"CDAT-CHUNK-ORDER", cdat_chunk_order, F, 1, {R_CDAT_CHUNK_BOUNDS}},
    [R_CHUNK_ENC_CONJUNCTION] = {"CHUNK-ENC-CONJUNCTION", chunk_enc_conjunction, F, 1, {R_CDAT_CHUNK_BOUNDS}},
    [R_CHUNK_ZSTD_FRAME] = {"CHUNK-ZSTD-FRAME", chunk_zstd_frame, F, 2,
                            {R_CDAT_CHUNK_BOUNDS, R_CDAT_CHUNK_LEN}},
    [R_CHUNK_VARINT_BOUND] = {"CHUNK-VARINT-BOUND", chunk_varint_bound, F, 1, {R_CHUNK_ZSTD_FRAME}},
    [R_CHUNK_STREAM_VALID] = {"CHUNK-STREAM-VALID", chunk_stream_valid, F, 1, {R_CHUNK_VARINT_BOUND}},
    [R_FOOT_RECORDS_TILE] = {"FOOT-RECORDS-TILE", foot_records_tile, F, 0, {0}},
    [R_FOOT_END_RECORD] = {"FOOT-END-RECORD", foot_end_record, F, 0, {0}},
    [R_FOOT_HASH] = {"FOOT-HASH", foot_hash, F, 1, {R_FOOT_END_RECORD}},
    [R_FOOT_RECORD_LENGTHS] = {"FOOT-RECORD-LENGTHS", foot_record_lengths, FT, 0, {0}},
    [R_FOOT_RECORD_ORDER] = {"FOOT-RECORD-ORDER", foot_record_order, FT, 0, {0}},
    [R_FOOT_TABLE_SCOPE] = {"FOOT-TABLE-SCOPE", foot_table_scope, FT, 1,
                            {R_FOOT_RECORD_LENGTHS}},
    [R_FOOT_FILE_HASH] = {"FOOT-FILE-HASH", foot_file_hash, FT, 2,
                          {R_FOOT_RECORD_LENGTHS, R_FOOT_TABLE_SCOPE}},
    [R_FOOT_SECTION_HASH] = {"FOOT-SECTION-HASH", foot_section_hash, FT, 2,
                             {R_FOOT_RECORD_LENGTHS, R_FOOT_TABLE_SCOPE}},
    [R_FOOT_WAVEFORM_COUNT] = {"FOOT-WAVEFORM-COUNT", foot_waveform_count, FT, 0, {0}},
    [R_FOOT_SAMPLES_RANGE] = {"FOOT-SAMPLES-RANGE", foot_samples_range, FT, 2,
                              {R_FOOT_RECORD_LENGTHS, R_AUDI_RECORDS_TILE}},
    [R_FOOT_SAMPLES_DURATION] = {"FOOT-SAMPLES-DURATION", foot_samples_duration, FT, 1,
                                 {R_FOOT_RECORD_LENGTHS}},
    [R_FOOT_PAUSEMAP_ORDER] = {"FOOT-PAUSEMAP-ORDER", foot_pausemap_order, FT, 1,
                               {R_FOOT_RECORD_LENGTHS}},
    [R_META_COVER_REF] = {"META-COVER-REF", meta_cover_ref, FT, 1, {R_META_WELLFORMED}},
    /* The next two are "by part" in A.15: each part has its own needs,
     * which the check handles itself. */
    [R_TEXT_UTF8] = {"TEXT-UTF8", text_utf8, F, 0, {0}},
    [R_RESERVED_ZERO] = {"RESERVED-ZERO", reserved_zero, 0, 0, {0}},
    [R_AUDI_CHAPTER_INDEPENDENT] = {"AUDI-CHAPTER-INDEPENDENT", audi_chapter_independent, F, 2,
                                    {R_AUDI_FRAME_DURATION, R_CHAP_RECORDS_VALID}},
};

/*
 * A.15: a rule is not evaluated when any rule it needs has failed or was
 * itself not evaluated. Returns the name of the blocking rule, or NULL.
 * A needed rule that has no check blocks nothing.
 */
static const char *blocked_by(const ctx *c, int id)
{
    static const int footer[3] = {R_FOOT_RECORDS_TILE, R_FOOT_END_RECORD, R_FOOT_HASH};
    const rule_def *r = &rules[id];
    int i;

#define BLOCKS(x)                                              \
    (c->rep->rules[x].result == LFAC_RULE_FAIL ||              \
     c->rep->rules[x].result == LFAC_RULE_NOT_EVALUATED)

    /* Every rule needs HDR-MAGIC-VERSION. */
    if (id != R_HDR_MAGIC_VERSION && BLOCKS(R_HDR_MAGIC_VERSION)) {
        return rules[R_HDR_MAGIC_VERSION].name;
    }
    if ((r->conv & NEEDS_FRAMING) && BLOCKS(R_SECT_FRAMING_BOUNDS)) {
        return rules[R_SECT_FRAMING_BOUNDS].name;
    }
    if (r->conv & NEEDS_FOOTER) {
        for (i = 0; i < 3; i++) {
            if (BLOCKS(footer[i])) {
                return rules[footer[i]].name;
            }
        }
    }
    for (i = 0; i < r->nneeds; i++) {
        if (BLOCKS(r->needs[i])) {
            return rules[r->needs[i]].name;
        }
    }
#undef BLOCKS
    return NULL;
}

lfac_status lfac_conform_run(const lfac_source *src, lfac_role role, const lfac_key *keys,
                             size_t n_keys, lfac_conform_report *report)
{
    ctx c;
    int id, k, fails = 0, unevaluated = 0;

    memset(&c, 0, sizeof c);
    memset(report, 0, sizeof *report);
    c.src = src;
    c.role = role;
    c.rep = report;
    c.keys = keys;
    c.n_keys = n_keys;
    c.io = LFAC_OK;
    for (k = 0; k < LFAC_SECT_UNKNOWN; k++) {
        c.first[k] = -1;
    }

    if (src->size >= LFAC_HEADER_LEN && rd(&c, 0, c.hdr, sizeof c.hdr)) {
        c.have_hdr = 1;
        c.flags = lfac_load_le16(c.hdr + 0x06);
        c.pre_skip = lfac_load_le16(c.hdr + 0x0A);
        c.duration_ms = lfac_load_le64(c.hdr + 0x0C);
        c.seek_off = lfac_load_le64(c.hdr + 0x14);
        c.payload_off = lfac_load_le64(c.hdr + 0x1C);
        c.footer_off = lfac_load_le64(c.hdr + 0x24);
        c.first_off = lfac_load_le64(c.hdr + 0x2C);
    }

    for (id = 0; id < LFAC_RULE_COUNT && c.io == LFAC_OK; id++) {
        lfac_rule_report *out = &report->rules[id];
        const char *blocker;

        out->name = rules[id].name;
        if (rules[id].check == NULL) {
            out->result = LFAC_RULE_NOT_IMPLEMENTED;
            continue;
        }
        report->implemented++;
        blocker = blocked_by(&c, id);
        if (blocker != NULL) {
            out->result = LFAC_RULE_NOT_EVALUATED;
            snprintf(out->detail, sizeof out->detail, "blocked by %s", blocker);
        } else {
            out->result = rules[id].check(&c, out->detail);
        }
        fails += out->result == LFAC_RULE_FAIL;
        unevaluated += out->result == LFAC_RULE_NOT_EVALUATED;
    }

    /* A.15's file verdicts. */
    report->verdict = fails ? "non-conforming" : unevaluated ? "incomplete" : "conforming";

    free(c.secs);
    free(c.foot);
    free(c.recs);
    free(c.sync);
    free(c.meta);
    free(c.prot);
    free(c.chap);
    free(c.chaps);
    free(c.seek);
    free(c.trsc);
    free(c.ciphers);
    free(c.held);
    free(c.chunks);
    return c.io;
}
