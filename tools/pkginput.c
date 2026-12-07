/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "pkginput.h"

#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>

#include "cbor.h"
#include "json.h"
#include "lfac/lfac_read.h"
#include "utf8.h"

#define SCHEMA 1
#define UNREPRESENTABLE 2
#define RULE 3

#define U8_MAX_ 0xFFu
#define U16_MAX_ 0xFFFFu
#define U32_MAX_ 0xFFFFFFFFu

/*
 * One loader, many checks, one way out. A rejection unwinds to pkg_load
 * with longjmp. Everything allocated is in the arena, so nothing leaks on
 * the way.
 */
typedef struct loader {
    pkg_input *in;
    pkg_error *err;
    const char *dir;
    jmp_buf out;
} loader;

static void reject(loader *L, int cls, const char *fmt, ...)
{
    va_list ap;
    L->err->cls = cls;
    va_start(ap, fmt);
    vsnprintf(L->err->reason, sizeof L->err->reason, fmt, ap);
    va_end(ap);
    /* The outcome is stored through a pointer and not in the loader: a
     * local changed after setjmp is indeterminate after longjmp. */
    L->err->result = PKG_REJECTED;
    longjmp(L->out, 1);
}

static void *alloc(loader *L, size_t n)
{
    void *p = arena_alloc(&L->in->a, n ? n : 1);
    if (p == NULL) {
        L->err->cls = 0;
        snprintf(L->err->reason, sizeof L->err->reason, "out of memory");
        L->err->result = PKG_ERROR;
        longjmp(L->out, 1);
    }
    return p;
}

/* ---- typed access to JSON ---- */

/* An object with only known keys. `known` is a NULL-terminated list in
 * which required keys come first, `n_required` of them. */
static const json_value *obj(loader *L, const json_value *v, const char *where,
                             const char *const *known, size_t n_required)
{
    size_t i, k;

    if (v == NULL || v->type != JSON_OBJECT) {
        reject(L, SCHEMA, "%s must be an object", where);
    }
    for (i = 0; i < v->count; i++) {
        const json_value *key = v->keys[i];
        int found = 0;
        if (v->items[i]->type == JSON_NULL) {
            continue; /* null means absent, whatever the key */
        }
        for (k = 0; known[k] != NULL && !found; k++) {
            found = !key->bad_unicode && key->str_len == strlen(known[k]) &&
                    memcmp(key->str, known[k], key->str_len) == 0;
        }
        if (!found) {
            reject(L, SCHEMA, "unknown key in %s", where);
        }
    }
    for (k = 0; k < n_required; k++) {
        if (json_get(v, known[k]) == NULL) {
            reject(L, SCHEMA, "missing required key %s in %s", known[k], where);
        }
    }
    return v;
}

/* An integer at least lo that fits its field. Below lo breaks the document
 * (class 1). Above the field's range cannot be represented (class 2). */
static uint64_t integer(loader *L, const json_value *v, const char *where, uint64_t lo,
                        uint64_t hi_field)
{
    if (v == NULL || v->type != JSON_INT) {
        reject(L, SCHEMA, "%s must be an integer", where);
    }
    if (v->negative || (!v->overflow && v->magnitude < lo)) {
        reject(L, SCHEMA, "%s is below %llu", where, (unsigned long long)lo);
    }
    if (v->overflow || v->magnitude > hi_field) {
        reject(L, UNREPRESENTABLE, "%s does not fit its field", where);
    }
    return v->magnitude;
}

/* A JSON number, read as binary64. An integer is accepted: JSON does not
 * tell 1 from 1.0. A value too large for a double is not a number here. */
static double number(loader *L, const json_value *v, const char *where)
{
    if (v == NULL || (v->type != JSON_INT && v->type != JSON_FLOAT) || !isfinite(v->number)) {
        reject(L, SCHEMA, "%s must be a number", where);
    }
    return v->number;
}

/* A string that is valid UTF-8 with no leading byte-order mark
 * (TEXT-UTF8). max_bytes of 0 means no limit. */
static lfac_span text(loader *L, const json_value *v, const char *where, size_t max_bytes)
{
    lfac_span s;
    if (v == NULL || v->type != JSON_STRING) {
        reject(L, SCHEMA, "%s must be a string", where);
    }
    if (v->bad_unicode) {
        reject(L, RULE, "%s is not valid UTF-8 (TEXT-UTF8)", where);
    }
    if (lfac_utf8_has_bom(v->str, v->str_len)) {
        reject(L, RULE, "%s starts with a byte-order mark (TEXT-UTF8)", where);
    }
    if (max_bytes != 0 && v->str_len > max_bytes) {
        reject(L, UNREPRESENTABLE, "%s is longer than %zu bytes", where, max_bytes);
    }
    s.p = v->str;
    s.n = v->str_len;
    return s;
}

static int hex_digit(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    /* Lowercase only, as the document's conventions say. */
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* digits of 0 means any even length. */
static lfac_span hex(loader *L, const json_value *v, const char *where, size_t digits)
{
    lfac_span s;
    uint8_t *out;
    size_t i;

    if (v == NULL || v->type != JSON_STRING || v->bad_unicode || v->str_len % 2 != 0) {
        reject(L, SCHEMA, "%s must be lowercase hex", where);
    }
    if (digits != 0 && v->str_len != digits) {
        reject(L, SCHEMA, "%s must be %zu hex digits", where, digits);
    }
    out = alloc(L, v->str_len / 2);
    for (i = 0; i < v->str_len; i += 2) {
        int hi = hex_digit(v->str[i]), lo = hex_digit(v->str[i + 1]);
        if (hi < 0 || lo < 0) {
            reject(L, SCHEMA, "%s must be lowercase hex", where);
        }
        out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    s.p = out;
    s.n = v->str_len / 2;
    return s;
}

/* Read a whole file into the arena. Returns 0 if it cannot be read. */
static int slurp(loader *L, const char *path, lfac_span *out)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf = NULL;
    size_t len = 0, cap = 0, got;

    if (f == NULL) {
        return 0;
    }
    /* Read in pieces: no seeking, so a directory or a pipe fails cleanly
     * and no file-size type is involved. */
    for (;;) {
        if (len == cap) {
            uint8_t *grown;
            cap = cap ? 2 * cap : 65536;
            grown = realloc(buf, cap);
            if (grown == NULL) {
                free(buf);
                fclose(f);
                alloc(L, SIZE_MAX); /* reports out of memory and unwinds */
            }
            buf = grown;
        }
        got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) {
            break;
        }
    }
    if (ferror(f)) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);
    {
        uint8_t *kept = arena_alloc(&L->in->a, len ? len : 1);
        if (kept == NULL) {
            free(buf);
            alloc(L, SIZE_MAX);
        }
        if (len > 0) {
            memcpy(kept, buf, len);
        }
        free(buf);
        out->p = kept;
        out->n = len;
    }
    return 1;
}

/* A path relative to the input directory, resolved to the file's bytes. */
static lfac_span file(loader *L, const json_value *v, const char *where)
{
    lfac_span data = {NULL, 0};
    char *path;
    size_t dir_len = strlen(L->dir);

    if (v == NULL || v->type != JSON_STRING || v->str_len == 0 || v->bad_unicode ||
        memchr(v->str, 0, v->str_len) != NULL) {
        reject(L, SCHEMA, "%s must be a path", where);
    }
    if (v->str[0] == '/') {
        reject(L, SCHEMA, "%s must be relative to the input directory", where);
    }
    path = alloc(L, dir_len + 1 + v->str_len + 1);
    memcpy(path, L->dir, dir_len);
    path[dir_len] = '/';
    memcpy(path + dir_len + 1, v->str, v->str_len);
    if (!slurp(L, path, &data)) {
        reject(L, SCHEMA, "%s does not resolve", where);
    }
    return data;
}

/* ---- the sections of input.json ---- */

static void load_header(loader *L, const json_value *top)
{
    static const char *const keys[] = {"channels", "pre_skip", "duration_ms", "quantum_ms",
                                       NULL};
    const json_value *h = obj(L, json_get(top, "header"), "header", keys, 4);
    const json_value *ch = json_get(h, "channels");
    lfac_write_input *w = &L->in->w;
    uint64_t v;

    if (ch->type != JSON_INT || ch->negative || ch->overflow ||
        (ch->magnitude != 1 && ch->magnitude != 2)) {
        reject(L, SCHEMA, "header.channels must be 1 or 2");
    }
    w->channels = (uint8_t)ch->magnitude;
    v = integer(L, json_get(h, "pre_skip"), "header.pre_skip", 0, U16_MAX_);
    if (v % 960u != 0) {
        reject(L, SCHEMA, "header.pre_skip must be a multiple of 960");
    }
    w->pre_skip = (uint16_t)v;
    w->duration_ms = integer(L, json_get(h, "duration_ms"), "header.duration_ms", 0,
                             UINT64_MAX);
    v = integer(L, json_get(h, "quantum_ms"), "header.quantum_ms", 20, U32_MAX_);
    if (v % 20u != 0) {
        reject(L, SCHEMA, "header.quantum_ms must be a multiple of 20");
    }
    L->in->w.quantum_ms = (uint32_t)v;
}

static void load_chapters(loader *L, const json_value *top)
{
    static const char *const keys[] = {"start_ms", "depth", "title", NULL};
    const json_value *list = json_get(top, "chapters");
    size_t i;

    if (list == NULL || list->type != JSON_ARRAY || list->count == 0) {
        reject(L, SCHEMA, "chapters must be a non-empty array");
    }
    L->in->chapters = alloc(L, list->count * sizeof *L->in->chapters);
    L->in->n_chapters = list->count;
    L->in->w.chapters = L->in->chapters;
    L->in->w.n_chapters = list->count;
    for (i = 0; i < list->count; i++) {
        const json_value *c = obj(L, list->items[i], "a chapter", keys, 3);
        lfac_chapter *out = &L->in->chapters[i];
        out->start_ms = integer(L, json_get(c, "start_ms"), "chapter start_ms", 0, UINT64_MAX);
        out->depth = (uint8_t)integer(L, json_get(c, "depth"), "chapter depth", 0, U8_MAX_);
        /* title_len is a u16 (A.7). */
        out->title = text(L, json_get(c, "title"), "chapter title", U16_MAX_);
    }
}

static lfac_span *text_array(loader *L, const json_value *v, const char *where, size_t *n)
{
    lfac_span *out;
    size_t i;
    if (v->type != JSON_ARRAY) {
        reject(L, SCHEMA, "%s must be an array", where);
    }
    out = alloc(L, v->count * sizeof *out);
    for (i = 0; i < v->count; i++) {
        out[i] = text(L, v->items[i], where, 0);
    }
    *n = v->count;
    return out;
}

/* Every key A.5 defines. An `extra` entry may not use one, cover_ref
 * included, since the writer derives it. */
static const char *const a5_keys[] = {
    "title", "subtitle", "authors", "narrators", "publisher", "language", "ids",
    "pubdate", "series", "description", "cover_thumb", "cover_ref", "loudness",
    "speed_hint", NULL};

static void load_meta(loader *L, const json_value *top)
{
    static const char *const keys[] = {
        "title", "subtitle", "publisher", "language", "pubdate", "description", "authors",
        "narrators", "ids", "series", "loudness", "speed_hint", "cover_thumb", "extra", NULL};
    static const char *const series_keys[] = {"name", "index", NULL};
    static const char *const loud_keys[] = {"i_lufs", "lra", "tp_dbfs", NULL};
    static const char *const speed_keys[] = {"min", "max", NULL};
    static const char *const extra_keys[] = {"key", "value_cbor", NULL};
    const json_value *m = obj(L, json_get(top, "meta"), "meta", keys, 0);
    lfac_meta *out = &L->in->meta;
    const json_value *v;
    size_t i, j;

#define TEXT(name, field, bit)                                   \
    if ((v = json_get(m, name)) != NULL) {                       \
        out->field = text(L, v, "meta." name, 0);                \
        out->present |= bit;                                     \
    }
    TEXT("title", title, LFAC_META_TITLE)
    TEXT("subtitle", subtitle, LFAC_META_SUBTITLE)
    TEXT("publisher", publisher, LFAC_META_PUBLISHER)
    TEXT("language", language, LFAC_META_LANGUAGE)
    TEXT("pubdate", pubdate, LFAC_META_PUBDATE)
    TEXT("description", description, LFAC_META_DESCRIPTION)
#undef TEXT

    if ((v = json_get(m, "authors")) != NULL) {
        out->authors = text_array(L, v, "meta.authors", &out->n_authors);
        out->present |= LFAC_META_AUTHORS;
    }
    if ((v = json_get(m, "narrators")) != NULL) {
        out->narrators = text_array(L, v, "meta.narrators", &out->n_narrators);
        out->present |= LFAC_META_NARRATORS;
    }
    if ((v = json_get(m, "ids")) != NULL) {
        if (v->type != JSON_OBJECT) {
            reject(L, SCHEMA, "meta.ids must be an object");
        }
        out->ids = alloc(L, v->count * sizeof *out->ids);
        for (i = 0; i < v->count; i++) {
            if (v->items[i]->type == JSON_NULL) {
                continue; /* null means absent */
            }
            out->ids[out->n_ids].key = text(L, v->keys[i], "meta.ids key", 0);
            out->ids[out->n_ids].value = text(L, v->items[i], "meta.ids value", 0);
            out->n_ids++;
        }
        out->present |= LFAC_META_IDS;
    }
    /* A nested META object is given whole or not at all: the table in
     * docs/packaging-input.md gives each as a fixed set of keys. */
    if ((v = json_get(m, "series")) != NULL) {
        const json_value *s = obj(L, v, "meta.series", series_keys, 2);
        out->series_name = text(L, json_get(s, "name"), "meta.series.name", 0);
        out->series_index = number(L, json_get(s, "index"), "meta.series.index");
        out->present |= LFAC_META_SERIES;
    }
    if ((v = json_get(m, "loudness")) != NULL) {
        const json_value *s = obj(L, v, "meta.loudness", loud_keys, 3);
        out->i_lufs = number(L, json_get(s, "i_lufs"), "meta.loudness.i_lufs");
        out->lra = number(L, json_get(s, "lra"), "meta.loudness.lra");
        out->tp_dbfs = number(L, json_get(s, "tp_dbfs"), "meta.loudness.tp_dbfs");
        out->present |= LFAC_META_LOUDNESS;
    }
    if ((v = json_get(m, "speed_hint")) != NULL) {
        const json_value *s = obj(L, v, "meta.speed_hint", speed_keys, 2);
        out->speed_min = number(L, json_get(s, "min"), "meta.speed_hint.min");
        out->speed_max = number(L, json_get(s, "max"), "meta.speed_hint.max");
        out->present |= LFAC_META_SPEED_HINT;
    }
    if ((v = json_get(m, "cover_thumb")) != NULL) {
        out->cover_thumb = file(L, v, "meta.cover_thumb");
        if (out->cover_thumb.n > LFAC_COVER_THUMB_CAP) {
            reject(L, RULE, "cover_thumb exceeds 32 768 bytes (META-BODY-CAP)");
        }
        out->present |= LFAC_META_COVER_THUMB;
    }
    if ((v = json_get(m, "extra")) != NULL) {
        if (v->type != JSON_ARRAY) {
            reject(L, SCHEMA, "meta.extra must be an array");
        }
        out->extra = alloc(L, v->count * sizeof *out->extra);
        for (i = 0; i < v->count; i++) {
            const json_value *e = obj(L, v->items[i], "a meta.extra entry", extra_keys, 2);
            lfac_span k = text(L, json_get(e, "key"), "meta.extra key", 0);
            lfac_span val;
            size_t pos = 0;
            unsigned tags = 0;

            for (j = 0; a5_keys[j] != NULL; j++) {
                if (k.n == strlen(a5_keys[j]) && memcmp(k.p, a5_keys[j], k.n) == 0) {
                    reject(L, SCHEMA, "meta.extra key %s is defined by A.5", a5_keys[j]);
                }
            }
            for (j = 0; j < out->n_extra; j++) {
                if (out->extra[j].key.n == k.n && memcmp(out->extra[j].key.p, k.p, k.n) == 0) {
                    reject(L, SCHEMA, "a meta.extra key is given twice");
                }
            }
            val = hex(L, json_get(e, "value_cbor"), "meta.extra value_cbor", 0);
            /* Exactly one well-formed item with no tag anywhere in it. */
            if (lfac_cbor_walk(val.p, val.n, &pos, &tags) != LFAC_OK || pos != val.n) {
                reject(L, RULE, "a meta.extra value is not one well-formed CBOR item "
                                "(META-WELLFORMED)");
            }
            if (tags != 0) {
                reject(L, RULE, "a meta.extra value holds a CBOR tag (META-KEYS-VALID)");
            }
            out->extra[out->n_extra].key = k;
            out->extra[out->n_extra].value = val;
            out->n_extra++;
        }
    }
    L->in->w.meta = out;
}

static void load_protection(loader *L, const json_value *top, int has_transcript,
                            int has_sync)
{
    static const char *const keys[] = {"key_granularity", "elect_chunk_encryption", "protect",
                                       NULL};
    static const char *const elect_keys[] = {"trsc", "sync", NULL};
    static const char *const protect_keys[] = {"scheme", "nonce", "keys", "subsample_enc_len",
                                               NULL};
    static const char *const key_keys[] = {"key_id", "key", NULL};
    const json_value *p = obj(L, json_get(top, "protection"), "protection", keys, 2);
    const json_value *g = json_get(p, "key_granularity");
    const json_value *e, *q, *v;
    lfac_write_input *w = &L->in->w;
    int per_chapter, subsample;
    lfac_key *out_keys;
    size_t i;

#define IS(val, word)                                                        \
    ((val)->type == JSON_STRING && !(val)->bad_unicode &&                    \
     (val)->str_len == strlen(word) && memcmp((val)->str, word, (val)->str_len) == 0)

    if (!IS(g, "title") && !IS(g, "chapter")) {
        reject(L, SCHEMA, "protection.key_granularity must be \"title\" or \"chapter\"");
    }
    per_chapter = IS(g, "chapter");
    /* key_count is a u16 (A.6), so per-chapter keys cap the chapter count. */
    if (per_chapter && L->in->n_chapters > U16_MAX_) {
        reject(L, UNREPRESENTABLE, "more than 65 535 chapters under per-chapter keys");
    }
    w->per_chapter_keys = per_chapter;
    w->key_count = per_chapter ? (uint16_t)L->in->n_chapters : 1;

    e = obj(L, json_get(p, "elect_chunk_encryption"), "protection.elect_chunk_encryption",
            elect_keys, 2);
    v = json_get(e, "trsc");
    if (v->type != JSON_BOOL || (v->boolean && !has_transcript)) {
        reject(L, SCHEMA, "elect_chunk_encryption.trsc must be a boolean, and false "
                          "when the file has no transcript");
    }
    L->in->w.elect_trsc = v->boolean;
    v = json_get(e, "sync");
    if (v->type != JSON_BOOL || (v->boolean && !has_sync)) {
        reject(L, SCHEMA, "elect_chunk_encryption.sync must be a boolean, and false "
                          "when the file has no sync map");
    }
    L->in->w.elect_sync = v->boolean;

    /* `protect` is required and may be null, and null means absent, so an
     * absent `protect` is read as null. */
    q = json_get(p, "protect");
    if (q == NULL) {
        return;
    }
    obj(L, q, "protection.protect", protect_keys, 3);
    v = json_get(q, "scheme");
    if (!IS(v, "full") && !IS(v, "subsample")) {
        reject(L, SCHEMA, "protect.scheme must be \"full\" or \"subsample\"");
    }
    subsample = IS(v, "subsample");
    v = json_get(q, "subsample_enc_len");
    if (subsample) {
        if (v == NULL) {
            reject(L, SCHEMA, "protect.subsample_enc_len is required for \"subsample\"");
        }
        L->in->protect.subsample_enc_len =
            (uint16_t)integer(L, v, "protect.subsample_enc_len", 16, U16_MAX_);
    } else if (v != NULL) {
        reject(L, SCHEMA, "protect.subsample_enc_len is forbidden for \"full\"");
    }
    v = json_get(q, "keys");
    if (v->type != JSON_ARRAY || v->count != w->key_count) {
        reject(L, SCHEMA, "protect.keys must have %u entries", (unsigned)w->key_count);
    }
    out_keys = alloc(L, v->count * sizeof *out_keys);
    for (i = 0; i < v->count; i++) {
        const json_value *k = obj(L, v->items[i], "a protect.keys entry", key_keys, 2);
        memcpy(out_keys[i].key_id, hex(L, json_get(k, "key_id"), "protect key_id", 32).p, 16);
        memcpy(out_keys[i].key, hex(L, json_get(k, "key"), "protect key", 32).p, 16);
    }
    memcpy(L->in->protect.nonce, hex(L, json_get(q, "nonce"), "protect.nonce", 16).p, 8);
    L->in->protect.scheme = subsample ? LFAC_SCHEME_SUBSAMPLE : LFAC_SCHEME_FULL;
    L->in->protect.keys = out_keys;
    L->in->protect.n_keys = v->count;
    L->in->has_protect = 1;
#undef IS
}

static void load_footer(loader *L, const json_value *top)
{
    static const char *const keys[] = {"total_samples", "waveform", "pause_map", NULL};
    static const char *const wave_keys[] = {"interval", "peaks", NULL};
    static const char *const pause_keys[] = {"min_pause_ms", "entries", NULL};
    const json_value *f = obj(L, json_get(top, "footer"), "footer", keys, 0);
    lfac_write_input *w = &L->in->w;
    const json_value *v;
    size_t i;

    if ((v = json_get(f, "total_samples")) != NULL) {
        w->total_samples = integer(L, v, "footer.total_samples", 0, UINT64_MAX);
        w->has_total_samples = 1;
    }
    if ((v = json_get(f, "waveform")) != NULL) {
        const json_value *wv = obj(L, v, "footer.waveform", wave_keys, 2);
        w->waveform_interval =
            (uint16_t)integer(L, json_get(wv, "interval"), "footer.waveform.interval", 0,
                              U16_MAX_);
        w->waveform_peaks = file(L, json_get(wv, "peaks"), "footer.waveform.peaks");
        w->has_waveform = 1;
    }
    if ((v = json_get(f, "pause_map")) != NULL) {
        const json_value *p = obj(L, v, "footer.pause_map", pause_keys, 2);
        const json_value *entries = json_get(p, "entries");
        lfac_pause *out;

        if (entries->type != JSON_ARRAY) {
            reject(L, SCHEMA, "footer.pause_map.entries must be an array");
        }
        if (entries->count > U32_MAX_) {
            reject(L, UNREPRESENTABLE, "too many pause map entries");
        }
        out = alloc(L, entries->count * sizeof *out);
        for (i = 0; i < entries->count; i++) {
            const json_value *pair = entries->items[i];
            if (pair->type != JSON_ARRAY || pair->count != 2) {
                reject(L, SCHEMA, "a pause map entry must be [start_ms, dur_ms]");
            }
            out[i].start_ms = (uint32_t)integer(L, pair->items[0], "pause start_ms", 0, U32_MAX_);
            out[i].dur_ms = (uint32_t)integer(L, pair->items[1], "pause dur_ms", 0, U32_MAX_);
        }
        w->min_pause_ms = (uint16_t)integer(L, json_get(p, "min_pause_ms"),
                                            "footer.pause_map.min_pause_ms", 0, U16_MAX_);
        w->pauses = out;
        w->n_pauses = (uint32_t)entries->count;
        w->has_pause_map = 1;
    }
}

/* ---- transcript and sync chunks ---- */

/*
 * Read a zstd frame's header and extent without decompressing (RFC 8878).
 * A writer checks every CHUNK-ZSTD-FRAME condition from the frame header
 * and the block headers and never decompresses a chunk
 * (docs/packaging-input.md). This is written by hand, like its Python
 * counterpart, so that the check does not rest on libzstd.
 *
 * Returns NULL, or what is wrong with the frame.
 */
typedef struct frame_info {
    int has_content_size;
    uint64_t content_size, window_size;
    int has_dict_id;
    size_t frame_len;
} frame_info;

static uint64_t load_le(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

static const char *frame_inspect(const uint8_t *d, size_t n, frame_info *out)
{
    static const size_t dict_sizes[4] = {0, 1, 2, 4}, fcs_sizes[4] = {0, 2, 4, 8};
    size_t pos = 4, fcs_size;
    unsigned fhd, window_descriptor = 0;
    int single_segment, has_checksum;

    if (n < 4 || d[0] != 0x28 || d[1] != 0xB5 || d[2] != 0x2F || d[3] != 0xFD) {
        return "no zstd frame magic";
    }
    if (pos >= n) {
        return "truncated frame header";
    }
    fhd = d[pos++];
    single_segment = (fhd & 0x20) != 0;
    if (fhd & 0x08) {
        return "reserved frame header bit set";
    }
    has_checksum = (fhd & 0x04) != 0;
    out->has_dict_id = (fhd & 0x03) != 0;
    if (!single_segment) {
        if (pos >= n) {
            return "truncated frame header";
        }
        window_descriptor = d[pos++];
    }
    /* pos is at most 6 here, and every addition below is bounded by a
     * small constant or checked against n first, so nothing wraps. */
    pos += dict_sizes[fhd & 0x03];
    fcs_size = (fhd >> 6) == 0 ? (single_segment ? 1u : 0u) : fcs_sizes[fhd >> 6];
    if (pos + fcs_size > n) {
        return "truncated frame header";
    }
    out->has_content_size = fcs_size != 0;
    out->content_size = 0;
    if (fcs_size != 0) {
        out->content_size = load_le(d + pos, fcs_size);
        if (fcs_size == 2) {
            out->content_size += 256; /* RFC 8878: the 2-byte form is offset by 256 */
        }
    }
    pos += fcs_size;
    if (single_segment) {
        /* With no window descriptor the whole content is one segment, so
         * the window is the content size. */
        out->window_size = out->content_size;
    } else {
        const uint64_t base = (uint64_t)1 << (10 + (window_descriptor >> 3));
        out->window_size = base + (base >> 3) * (window_descriptor & 7);
    }
    /* Block headers are 3 bytes, little-endian: bit 0 the last-block
     * flag, bits 1-2 the type, bits 3-23 the size. */
    for (;;) {
        uint32_t header;
        size_t step;
        if (n - pos < 3) {
            return "truncated block header";
        }
        header = (uint32_t)load_le(d + pos, 3);
        pos += 3;
        if (((header >> 1) & 3) == 3) {
            return "reserved block type";
        }
        /* An RLE block stores one byte, whatever size it expands to. */
        step = ((header >> 1) & 3) == 1 ? 1 : (size_t)(header >> 3);
        if (step > n - pos) {
            return "truncated block";
        }
        pos += step;
        if (header & 1) {
            break;
        }
    }
    if (has_checksum) {
        if (n - pos < 4) {
            return "truncated checksum";
        }
        pos += 4;
    }
    out->frame_len = pos;
    return NULL;
}

#define CHUNK_LEN_CAP_ 268435456u /* A.8 */
#define WINDOW_CAP_ 8388608u      /* A.8: 8 MiB */

/* Every CHUNK-ZSTD-FRAME condition, and CDAT-CHUNK-LEN. */
static void check_frame(loader *L, lfac_span data, uint64_t raw_len, const char *where)
{
    frame_info info;
    const char *bad;

    if (data.n > CHUNK_LEN_CAP_) {
        reject(L, RULE, "%s: comp_len exceeds 256 MiB (CDAT-CHUNK-LEN)", where);
    }
    if (raw_len > CHUNK_LEN_CAP_) {
        reject(L, RULE, "%s: raw_len exceeds 268 435 456 (CHUNK-ZSTD-FRAME)", where);
    }
    bad = frame_inspect(data.p, data.n, &info);
    if (bad != NULL) {
        reject(L, RULE, "%s: not a zstd frame: %s (CHUNK-ZSTD-FRAME)", where, bad);
    }
    if (info.frame_len != data.n) {
        reject(L, RULE, "%s: not exactly one zstd frame (CHUNK-ZSTD-FRAME)", where);
    }
    if (info.has_dict_id) {
        reject(L, RULE, "%s: frame carries a dictionary ID (CHUNK-ZSTD-FRAME)", where);
    }
    if (!info.has_content_size) {
        reject(L, RULE, "%s: frame header has no content size (CHUNK-ZSTD-FRAME)", where);
    }
    if (info.content_size != raw_len) {
        reject(L, RULE, "%s: raw_len disagrees with the frame (CHUNK-ZSTD-FRAME)", where);
    }
    if (info.window_size > WINDOW_CAP_) {
        reject(L, RULE, "%s: window exceeds 8 MiB (CHUNK-ZSTD-FRAME)", where);
    }
}

/* A chunks array: one entry per chapter, each null or { path, raw_len }. */
static lfac_chunk *load_chunks(loader *L, const json_value *v, const char *where)
{
    static const char *const keys[] = {"path", "raw_len", NULL};
    const size_t n_chapters = L->in->n_chapters;
    lfac_chunk *out;
    size_t i;

    if (v == NULL || v->type != JSON_ARRAY) {
        reject(L, SCHEMA, "%s must be an array", where);
    }
    if (v->count != n_chapters) {
        reject(L, SCHEMA, "%s has %zu entries for %zu chapters", where, v->count, n_chapters);
    }
    out = alloc(L, n_chapters * sizeof *out);
    for (i = 0; i < n_chapters; i++) {
        const json_value *c = v->items[i];
        char here[96];
        uint64_t raw_len;

        if (c->type == JSON_NULL) {
            continue; /* an all-zero descriptor (A.8) */
        }
        snprintf(here, sizeof here, "%s[%zu]", where, i);
        obj(L, c, here, keys, 2);
        raw_len = integer(L, json_get(c, "raw_len"), here, 0, U32_MAX_);
        out[i].data = file(L, json_get(c, "path"), here);
        check_frame(L, out[i].data, raw_len, here);
        out[i].raw_len = (uint32_t)raw_len;
        out[i].present = 1;
    }
    return out;
}

static void load_transcript(loader *L, const json_value *top)
{
    static const char *const keys[] = {"granularity", "chunks", NULL};
    const json_value *t = json_get(top, "transcript"), *g;
    lfac_write_input *w = &L->in->w;

    if (t == NULL) {
        return;
    }
    obj(L, t, "transcript", keys, 2);
    g = json_get(t, "granularity");
    if (g->type != JSON_INT || g->negative || g->overflow ||
        (g->magnitude != 1 && g->magnitude != 2)) {
        reject(L, SCHEMA, "transcript.granularity must be 1 or 2");
    }
    w->transcript_granularity = (uint8_t)g->magnitude;
    w->transcript_chunks = load_chunks(L, json_get(t, "chunks"), "transcript.chunks");
    w->has_transcript = 1;
}

static void load_sync(loader *L, const json_value *top)
{
    static const char *const keys[] = {"edition_id", "locator_scheme", "anchor_granularity",
                                       "content_hash", "chunks", NULL};
    const json_value *list = json_get(top, "sync");
    lfac_write_input *w = &L->in->w;
    lfac_edition_input *out;
    size_t i;

    if (list == NULL) {
        return;
    }
    if (list->type != JSON_ARRAY) {
        reject(L, SCHEMA, "sync must be an array");
    }
    if (list->count > LFAC_SYNC_MAX_EDITIONS) {
        reject(L, RULE, "more than 127 editions (SYNC-EDITION-COUNT)");
    }
    out = alloc(L, list->count * sizeof *out);
    for (i = 0; i < list->count; i++) {
        const json_value *e = list->items[i], *g;
        char here[64], sub[96];
        uint64_t scheme;
        lfac_span hash;

        snprintf(here, sizeof here, "sync[%zu]", i);
        obj(L, e, here, keys, 5);
        snprintf(sub, sizeof sub, "%s.edition_id", here);
        out[i].edition_id = text(L, json_get(e, "edition_id"), sub, U16_MAX_);
        snprintf(sub, sizeof sub, "%s.locator_scheme", here);
        scheme = integer(L, json_get(e, "locator_scheme"), sub, 0, 255);
        /* A.15 SYNC-DESCRIPTOR-WALK: 0x01, or the private range 0x80 to
         * 0xFF. 0x00 and 0x02 to 0x7F are reserved. */
        if (scheme != 0x01 && scheme < 0x80) {
            reject(L, RULE, "%s.locator_scheme is reserved (SYNC-DESCRIPTOR-WALK)", here);
        }
        out[i].locator_scheme = (uint8_t)scheme;
        g = json_get(e, "anchor_granularity");
        if (g->type != JSON_INT || g->negative || g->overflow ||
            (g->magnitude != 1 && g->magnitude != 2)) {
            reject(L, SCHEMA, "%s.anchor_granularity must be 1 or 2", here);
        }
        out[i].anchor_granularity = (uint8_t)g->magnitude;
        snprintf(sub, sizeof sub, "%s.content_hash", here);
        hash = hex(L, json_get(e, "content_hash"), sub, 64);
        memcpy(out[i].content_hash, hash.p, 32);
        snprintf(sub, sizeof sub, "%s.chunks", here);
        out[i].chunks = load_chunks(L, json_get(e, "chunks"), sub);
    }
    w->editions = out;
    w->n_editions = list->count;
}

/* ---- class 3: the file would fail an A.15 rule the writer evaluates ---- */

static uint64_t ceil_div(uint64_t a, uint64_t b)
{
    return a / b + (a % b != 0);
}

static void check_program(loader *L)
{
    const lfac_write_input *w = &L->in->w;
    const uint8_t *p = w->audi_body.p;
    const size_t len = w->audi_body.n;
    const uint64_t dur = w->duration_ms;
    size_t o = 0, i;
    uint64_t n = 0, prev = 0, prev_end = 0;
    uint64_t last_at_depth[256];
    int depth_seen[256] = {0};

    /* AUDI-RECORDS-TILE and AUDI-PLEN-NONZERO. Only the length prefixes
     * are read: packet payloads are trusted. */
    while (o < len) {
        size_t plen;
        if (len - o < 2) {
            reject(L, RULE, "audio.packets does not tile (AUDI-RECORDS-TILE)");
        }
        plen = (size_t)p[o] | ((size_t)p[o + 1] << 8);
        if (plen == 0) {
            reject(L, RULE, "audio.packets holds a record with plen 0 (AUDI-PLEN-NONZERO)");
        }
        if (plen > len - o - 2) {
            reject(L, RULE, "audio.packets does not tile (AUDI-RECORDS-TILE)");
        }
        o += 2 + plen;
        n++;
    }
    L->in->n_records = n;

    /* HDR-DURATION-RECORDS: (N - 1) x 20 < duration_ms <= N x 20. */
    if (dur > n * 20u || (n > 0 && dur <= (n - 1) * 20u)) {
        reject(L, RULE, "duration_ms does not fit the record count (HDR-DURATION-RECORDS)");
    }

    /* CHAP-RECORDS-VALID. */
    if (L->in->chapters[0].start_ms != 0) {
        reject(L, RULE, "chapter 0 does not start at 0 (CHAP-RECORDS-VALID)");
    }
    for (i = 0; i < L->in->n_chapters; i++) {
        const lfac_chapter *c = &L->in->chapters[i];
        if (c->start_ms >= dur) {
            reject(L, RULE, "a chapter starts at or after duration_ms (CHAP-RECORDS-VALID)");
        }
        if (c->start_ms < prev) {
            reject(L, RULE, "chapters are out of order (CHAP-RECORDS-VALID)");
        }
        /* Starts are non-decreasing, so an equal start at the same depth
         * can only be the most recent record of that depth. */
        if (depth_seen[c->depth] && last_at_depth[c->depth] == c->start_ms) {
            reject(L, RULE, "two chapters share a start at one depth (CHAP-RECORDS-VALID)");
        }
        if (c->depth > 0 && !depth_seen[c->depth - 1]) {
            reject(L, RULE, "a chapter has no earlier record one level up "
                            "(CHAP-RECORDS-VALID)");
        }
        depth_seen[c->depth] = 1;
        last_at_depth[c->depth] = c->start_ms;
        prev = c->start_ms;
    }

    /* entry_count is a u32 (A.11). */
    if (dur / w->quantum_ms + 1 > U32_MAX_) {
        reject(L, UNREPRESENTABLE, "entry_count does not fit a u32");
    }

    if (w->has_total_samples) {
        const uint64_t ts = w->total_samples;
        if (ts > n * 960u || (n > 0 && ts <= (n - 1) * 960u)) {
            reject(L, RULE, "total_samples does not fit the record count "
                            "(FOOT-SAMPLES-RANGE)");
        }
        if (ts < w->pre_skip) {
            reject(L, RULE, "total_samples is below pre_skip (FOOT-SAMPLES-RANGE)");
        }
        if (dur != ceil_div(ts, 48)) {
            reject(L, RULE, "duration_ms is not the ceiling of total_samples / 48 "
                            "(FOOT-SAMPLES-DURATION)");
        }
    }
    if (w->has_waveform) {
        /* interval is in tenths of a second (A.13). */
        if (w->waveform_interval < 1) {
            reject(L, RULE, "waveform interval is 0 (FOOT-WAVEFORM-COUNT)");
        }
        if (w->waveform_peaks.n != ceil_div(dur, (uint64_t)w->waveform_interval * 100u)) {
            reject(L, RULE, "waveform length does not match duration_ms "
                            "(FOOT-WAVEFORM-COUNT)");
        }
    }
    if (w->has_pause_map) {
        uint32_t k;
        for (k = 0; k < w->n_pauses; k++) {
            const uint64_t start = w->pauses[k].start_ms, d = w->pauses[k].dur_ms;
            if (start < prev_end) {
                reject(L, RULE, "pause map is unsorted or overlapping (FOOT-PAUSEMAP-ORDER)");
            }
            if (start + d > dur) {
                reject(L, RULE, "a pause runs past duration_ms (FOOT-PAUSEMAP-ORDER)");
            }
            if (d < w->min_pause_ms) {
                reject(L, RULE, "a pause is shorter than min_pause_ms "
                                "(FOOT-PAUSEMAP-ORDER)");
            }
            prev_end = start + d;
        }
    }
}

pkg_result pkg_load(const char *directory, pkg_input *in, pkg_error *err)
{
    static const char *const top_keys[] = {
        "packaging_input_version", "header", "meta", "chapters", "audio", "protection",
        "footer", "cover", "transcript", "sync", NULL};
    static const char *const audio_keys[] = {"packets", NULL};
    loader L;
    lfac_span json_text;
    const json_value *top, *v;
    const char *json_error = NULL;
    char *path;
    int has_transcript, has_sync;

    memset(in, 0, sizeof *in);
    memset(err, 0, sizeof *err);
    L.in = in;
    L.err = err;
    L.dir = directory;
    if (setjmp(L.out) != 0) {
        return err->result;
    }

    {
        const size_t n = strlen(directory) + sizeof "/input.json";
        path = alloc(&L, n);
        snprintf(path, n, "%s/input.json", directory);
    }
    if (!slurp(&L, path, &json_text)) {
        reject(&L, SCHEMA, "input.json not found");
    }
    if (lfac_utf8_has_bom(json_text.p, json_text.n)) {
        reject(&L, SCHEMA, "input.json starts with a byte-order mark");
    }
    if (!lfac_utf8_valid(json_text.p, json_text.n)) {
        reject(&L, SCHEMA, "input.json is not valid UTF-8");
    }
    top = json_parse(&in->a, json_text.p, json_text.n, &json_error);
    if (top == NULL) {
        if (in->a.failed) {
            alloc(&L, SIZE_MAX);
        }
        reject(&L, SCHEMA, "input.json is not valid JSON: %s", json_error);
    }

    obj(&L, top, "input.json", top_keys, 7);
    v = json_get(top, "packaging_input_version");
    if (v->type != JSON_INT || v->negative || v->overflow || v->magnitude != 1) {
        reject(&L, SCHEMA, "packaging_input_version must be 1");
    }

    load_header(&L, top);
    load_chapters(&L, top);
    load_meta(&L, top);
    if ((v = json_get(top, "cover")) != NULL) {
        in->w.cover = file(&L, v, "cover");
        in->w.has_cover = 1;
    }
    obj(&L, json_get(top, "audio"), "audio", audio_keys, 1);
    in->w.audi_body = file(&L, json_get(json_get(top, "audio"), "packets"), "audio.packets");

    load_transcript(&L, top);
    load_sync(&L, top);
    has_transcript = in->w.has_transcript;
    has_sync = in->w.n_editions > 0;

    load_protection(&L, top, has_transcript, has_sync);
    load_footer(&L, top);
    check_program(&L);
    return PKG_OK;
}

int pkg_core_check(const pkg_input *in)
{
    lfac_meta meta = in->meta;
    uint8_t *body = NULL;
    size_t meta_len = 0, k;
    uint64_t chap_need = 4, off = 64;
    uint64_t lens[6];

    if (in->w.has_cover) {
        meta.cover_len = in->w.cover.n;
        meta.present |= LFAC_META_COVER_REF;
    }
    if (lfac_meta_encode(&meta, &body, &meta_len) != LFAC_OK) {
        return PKG_CORE_ERROR;
    }
    free(body);
    for (k = 0; k < in->n_chapters; k++) {
        chap_need += 16 + in->chapters[k].title.n;
    }
    lens[0] = meta_len;
    lens[1] = 8u + 16u * (uint64_t)in->w.key_count;
    lens[2] = chap_need;
    lens[3] = 8 + 12 * (in->w.duration_ms / in->w.quantum_ms + 1);
    /* TRSC and SYNC sit ahead of AUDI too (A.2). */
    lens[4] = in->w.has_transcript ? 8 + 16 * (uint64_t)in->n_chapters : 0;
    lens[5] = in->w.n_editions > 0 ? 8 : 0;
    for (k = 0; k < in->w.n_editions; k++) {
        lens[5] += 40 + in->w.editions[k].edition_id.n + 16 * (uint64_t)in->n_chapters;
    }
    for (k = 0; k < 6; k++) {
        if (k < 4 || lens[k] != 0) {
            off += 16 + lens[k] + (8 - lens[k] % 8) % 8;
        }
    }
    if (meta_len > LFAC_META_BODY_CAP) {
        return PKG_CORE_META_CAP;
    }
    return off > 2097152u ? PKG_CORE_TOO_BIG : PKG_CORE_FITS;
}

void pkg_free(pkg_input *in)
{
    arena_free(&in->a);
}
