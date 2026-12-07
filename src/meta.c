/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>
#include <string.h>

#include "cbor.h"
#include "meta_internal.h"
#include "utf8.h"

/* ---- encoding ---------------------------------------------------------------- */

static void key(lfac_cbor_map *m, const char *name)
{
    lfac_cbor_map_key(m);
    lfac_cbor_tstr(&m->scratch, (const uint8_t *)name, strlen(name));
    lfac_cbor_map_value(m);
}

static void text_pair(lfac_cbor_map *m, const char *name, lfac_span v)
{
    key(m, name);
    lfac_cbor_tstr(&m->scratch, v.p, v.n);
    lfac_cbor_map_end(m);
}

static void float_pair(lfac_cbor_map *m, const char *name, double v)
{
    key(m, name);
    lfac_cbor_float64(&m->scratch, v);
    lfac_cbor_map_end(m);
}

static void text_array_pair(lfac_cbor_map *m, const char *name, const lfac_span *v, size_t n)
{
    size_t i;
    key(m, name);
    lfac_cbor_head(&m->scratch, 4, n);
    for (i = 0; i < n; i++) {
        lfac_cbor_tstr(&m->scratch, v[i].p, v[i].n);
    }
    lfac_cbor_map_end(m);
}

/* Finish a nested map as the value of the pair open in `outer`. */
static lfac_status nested_end(lfac_cbor_map *outer, lfac_cbor_map *inner)
{
    lfac_status st = lfac_cbor_map_emit(inner, &outer->scratch);
    lfac_cbor_map_end(outer);
    return st;
}

lfac_status lfac_meta_encode(const lfac_meta *in, uint8_t **body, size_t *body_len)
{
    lfac_cbor_map m, sub;
    lfac_buf out = {0};
    lfac_status st = LFAC_OK, s2;
    size_t i;

    memset(&m, 0, sizeof m);
    *body = NULL;
    *body_len = 0;

    if (in->present & LFAC_META_TITLE) text_pair(&m, "title", in->title);
    if (in->present & LFAC_META_SUBTITLE) text_pair(&m, "subtitle", in->subtitle);
    if (in->present & LFAC_META_PUBLISHER) text_pair(&m, "publisher", in->publisher);
    if (in->present & LFAC_META_LANGUAGE) text_pair(&m, "language", in->language);
    if (in->present & LFAC_META_PUBDATE) text_pair(&m, "pubdate", in->pubdate);
    if (in->present & LFAC_META_DESCRIPTION) text_pair(&m, "description", in->description);
    if (in->present & LFAC_META_AUTHORS) {
        text_array_pair(&m, "authors", in->authors, in->n_authors);
    }
    if (in->present & LFAC_META_NARRATORS) {
        text_array_pair(&m, "narrators", in->narrators, in->n_narrators);
    }
    if (in->present & LFAC_META_IDS) {
        memset(&sub, 0, sizeof sub);
        key(&m, "ids");
        for (i = 0; i < in->n_ids; i++) {
            lfac_cbor_map_key(&sub);
            lfac_cbor_tstr(&sub.scratch, in->ids[i].key.p, in->ids[i].key.n);
            lfac_cbor_map_value(&sub);
            lfac_cbor_tstr(&sub.scratch, in->ids[i].value.p, in->ids[i].value.n);
            lfac_cbor_map_end(&sub);
        }
        s2 = nested_end(&m, &sub);
        st = st != LFAC_OK ? st : s2;
    }
    if (in->present & LFAC_META_SERIES) {
        memset(&sub, 0, sizeof sub);
        key(&m, "series");
        text_pair(&sub, "name", in->series_name);
        /* D1: binary64 even when the index is a whole number. */
        float_pair(&sub, "index", in->series_index);
        s2 = nested_end(&m, &sub);
        st = st != LFAC_OK ? st : s2;
    }
    if (in->present & LFAC_META_COVER_THUMB) {
        key(&m, "cover_thumb");
        lfac_cbor_bstr(&m.scratch, in->cover_thumb.p, in->cover_thumb.n);
        lfac_cbor_map_end(&m);
    }
    if (in->present & LFAC_META_COVER_REF) {
        memset(&sub, 0, sizeof sub);
        key(&m, "cover_ref");
        key(&sub, "len");
        lfac_cbor_uint(&sub.scratch, in->cover_len);
        lfac_cbor_map_end(&sub);
        key(&sub, "hash");
        lfac_cbor_bstr(&sub.scratch, in->cover_hash, sizeof in->cover_hash);
        lfac_cbor_map_end(&sub);
        s2 = nested_end(&m, &sub);
        st = st != LFAC_OK ? st : s2;
    }
    if (in->present & LFAC_META_LOUDNESS) {
        memset(&sub, 0, sizeof sub);
        key(&m, "loudness");
        float_pair(&sub, "i_lufs", in->i_lufs);
        float_pair(&sub, "lra", in->lra);
        float_pair(&sub, "tp_dbfs", in->tp_dbfs);
        s2 = nested_end(&m, &sub);
        st = st != LFAC_OK ? st : s2;
    }
    if (in->present & LFAC_META_SPEED_HINT) {
        memset(&sub, 0, sizeof sub);
        key(&m, "speed_hint");
        float_pair(&sub, "min", in->speed_min);
        float_pair(&sub, "max", in->speed_max);
        s2 = nested_end(&m, &sub);
        st = st != LFAC_OK ? st : s2;
    }
    for (i = 0; i < in->n_extra; i++) {
        /* An unknown key: its encoded value is copied verbatim, and the
         * sort puts it where its key demands (A.5). */
        lfac_cbor_map_key(&m);
        lfac_cbor_tstr(&m.scratch, in->extra[i].key.p, in->extra[i].key.n);
        lfac_cbor_map_value(&m);
        lfac_buf_put(&m.scratch, in->extra[i].value.p, in->extra[i].value.n);
        lfac_cbor_map_end(&m);
    }

    s2 = lfac_cbor_map_emit(&m, &out);
    st = st != LFAC_OK ? st : s2;
    if (st == LFAC_OK && out.failed) {
        st = LFAC_ERR_NOMEM;
    }
    if (st != LFAC_OK) {
        lfac_buf_free(&out);
        return st;
    }
    *body = out.p;
    *body_len = out.len;
    return LFAC_OK;
}

/* ---- the top-level map ------------------------------------------------------- */

static const char *const recognized[] = {
    "title", "subtitle", "authors", "narrators", "publisher", "language", "ids",
    "pubdate", "series", "description", "cover_thumb", "cover_ref", "loudness",
    "speed_hint"};

static int is_recognized(const uint8_t *k, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof recognized / sizeof recognized[0]; i++) {
        if (strlen(recognized[i]) == n && memcmp(recognized[i], k, n) == 0) {
            return 1;
        }
    }
    return 0;
}

lfac_status lfac_meta_wellformed(const uint8_t *body, size_t len, unsigned *tags)
{
    lfac_cbor_item top;
    size_t pos = 0, p;
    uint64_t pairs = 0;
    lfac_status st;

    *tags = 0;
    st = lfac_cbor_read_head(body, len, 0, &top);
    if (st != LFAC_OK || top.major != 5) {
        return LFAC_ERR_CBOR; /* not a map */
    }
    st = lfac_cbor_walk(body, len, &pos, tags);
    if (st != LFAC_OK || pos != len) {
        return LFAC_ERR_CBOR; /* not well-formed, or bytes after the map */
    }
    /* Every key is a text string. The map is known to be well-formed, so
     * this second pass cannot run off the end. */
    p = top.head_len;
    for (;;) {
        lfac_cbor_item k;
        unsigned t = 0;
        if (top.indefinite ? body[p] == 0xFF : pairs == top.arg) {
            break;
        }
        lfac_cbor_read_head(body, len, p, &k);
        if (k.major != 3) {
            return LFAC_ERR_CBOR;
        }
        lfac_cbor_walk(body, len, &p, &t);
        lfac_cbor_walk(body, len, &p, &t);
        pairs++;
    }
    return LFAC_OK;
}

/* Visit each top-level pair of a well-formed body. The key is given as its
 * text (chunks of an indefinite key are joined into `joined`). */
typedef struct pair_iter {
    const uint8_t *body;
    size_t len, pos;
    lfac_cbor_item top;
    uint64_t done;
    lfac_buf joined;
    lfac_span key;      /* the key's text */
    size_t val_off, val_len;
} pair_iter;

static void iter_begin(pair_iter *it, const uint8_t *body, size_t len)
{
    memset(it, 0, sizeof *it);
    it->body = body;
    it->len = len;
    lfac_cbor_read_head(body, len, 0, &it->top);
    it->pos = it->top.head_len;
}

static int iter_next(pair_iter *it)
{
    size_t kpos = it->pos;
    unsigned t = 0;

    if (it->top.indefinite ? it->body[it->pos] == 0xFF : it->done == it->top.arg) {
        return 0;
    }
    /* Put the key in deterministic form to get at its text in one piece. */
    it->joined.len = 0;
    lfac_cbor_canonical(it->body, it->len, &kpos, &it->joined);
    if (!it->joined.failed) {
        lfac_cbor_item k;
        lfac_cbor_read_head(it->joined.p, it->joined.len, 0, &k);
        it->key.p = it->joined.p + k.head_len;
        it->key.n = (size_t)k.arg;
    }
    it->val_off = kpos;
    it->pos = kpos;
    lfac_cbor_walk(it->body, it->len, &it->pos, &t);
    it->val_len = it->pos - it->val_off;
    it->done++;
    return 1;
}

lfac_status lfac_meta_canonical(const uint8_t *body, size_t len, lfac_buf *out)
{
    lfac_cbor_map m;
    pair_iter it;
    lfac_status st = LFAC_OK;

    memset(&m, 0, sizeof m);
    iter_begin(&it, body, len);
    while (st == LFAC_OK && iter_next(&it)) {
        lfac_cbor_map_key(&m);
        lfac_cbor_tstr(&m.scratch, it.key.p, it.key.n);
        lfac_cbor_map_value(&m);
        if (is_recognized(it.key.p, it.key.n)) {
            size_t p = it.val_off;
            st = lfac_cbor_canonical(body, len, &p, &m.scratch);
        } else {
            lfac_buf_put(&m.scratch, body + it.val_off, it.val_len);
        }
        lfac_cbor_map_end(&m);
    }
    if (it.joined.failed) {
        st = LFAC_ERR_NOMEM;
    }
    lfac_buf_free(&it.joined);
    if (st != LFAC_OK) {
        lfac_buf dummy = {0};
        lfac_cbor_map_emit(&m, &dummy);
        lfac_buf_free(&dummy);
        return st;
    }
    st = lfac_cbor_map_emit(&m, out);
    return st == LFAC_OK && out->failed ? LFAC_ERR_NOMEM : st;
}

int lfac_meta_find(const uint8_t *body, size_t len, const char *name, lfac_span *value)
{
    pair_iter it;
    int found = 0;

    iter_begin(&it, body, len);
    while (!found && iter_next(&it)) {
        if (!it.joined.failed && it.key.n == strlen(name) &&
            memcmp(it.key.p, name, it.key.n) == 0) {
            value->p = body + it.val_off;
            value->n = it.val_len;
            found = 1;
        }
    }
    lfac_buf_free(&it.joined);
    return found;
}

/* Check every text string in one deterministic item, at any depth. */
static int item_text_valid(const uint8_t *d, size_t len, size_t *pos)
{
    lfac_cbor_item it;
    uint64_t n;

    lfac_cbor_read_head(d, len, *pos, &it);
    *pos += it.head_len;
    switch (it.major) {
    case 2:
        *pos += (size_t)it.arg;
        return 1;
    case 3: {
        const uint8_t *p = d + *pos;
        *pos += (size_t)it.arg;
        return lfac_utf8_valid(p, (size_t)it.arg) && !lfac_utf8_has_bom(p, (size_t)it.arg);
    }
    case 4:
    case 5:
        for (n = it.arg * (it.major == 4 ? 1u : 2u); n > 0; n--) {
            if (!item_text_valid(d, len, pos)) {
                return 0;
            }
        }
        return 1;
    case 6:
        return item_text_valid(d, len, pos);
    default:
        return 1;
    }
}

int lfac_meta_text_valid(const uint8_t *body, size_t len)
{
    pair_iter it;
    lfac_buf canon = {0};
    int ok = 1;

    iter_begin(&it, body, len);
    while (ok == 1 && iter_next(&it)) {
        size_t p = it.val_off, q = 0;
        if (it.joined.failed) {
            ok = -1;
            break;
        }
        if (!is_recognized(it.key.p, it.key.n)) {
            continue;
        }
        /* Deterministic form first, so that a string written in chunks is
         * judged as the one string it is. */
        canon.len = 0;
        if (lfac_cbor_canonical(body, len, &p, &canon) != LFAC_OK || canon.failed) {
            ok = canon.failed ? -1 : 1; /* a repeated inner key: not this rule's concern */
            continue;
        }
        ok = item_text_valid(canon.p, canon.len, &q);
    }
    lfac_buf_free(&canon);
    lfac_buf_free(&it.joined);
    return ok;
}

/* ---- decoding ---------------------------------------------------------------- */

void lfac_meta_free(lfac_meta *m, void *storage_in);

/* What the decoder allocates. Spans in the lfac_meta point into canon. */
typedef struct storage {
    lfac_buf canon;
    lfac_span *authors, *narrators;
    lfac_kv *ids, *extra;
} storage;

/* A cursor over deterministic bytes. Every read checks the type A.5
 * states, and a mismatch is LFAC_ERR_META_TYPE. */
typedef struct cur {
    const uint8_t *d;
    size_t len, pos;
    int bad;
} cur;

static lfac_cbor_item head(cur *c)
{
    lfac_cbor_item it;
    memset(&it, 0, sizeof it);
    if (lfac_cbor_read_head(c->d, c->len, c->pos, &it) != LFAC_OK) {
        c->bad = 1;
        it.major = 99;
    } else {
        c->pos += it.head_len;
    }
    return it;
}

static lfac_span str(cur *c, unsigned major)
{
    lfac_span s = {NULL, 0};
    lfac_cbor_item it = head(c);
    if (c->bad || it.major != major || it.indefinite || it.arg > c->len - c->pos) {
        c->bad = 1;
        return s;
    }
    s.p = c->d + c->pos;
    s.n = (size_t)it.arg;
    c->pos += s.n;
    return s;
}

static double flt(cur *c)
{
    lfac_cbor_item it = head(c);
    double v = 0;
    /* After canonicalization every float is binary64. An integer here is
     * a wrong type: A.5 says float. */
    if (c->bad || it.major != 7 || it.info != 27) {
        c->bad = 1;
        return 0;
    }
    memcpy(&v, &it.arg, sizeof v);
    return v;
}

static uint64_t map_count(cur *c)
{
    lfac_cbor_item it = head(c);
    if (c->bad || it.major != 5 || it.indefinite) {
        c->bad = 1;
        return 0;
    }
    return it.arg;
}

static int key_is(lfac_span k, const char *name)
{
    return k.n == strlen(name) && memcmp(k.p, name, k.n) == 0;
}

static void skip(cur *c)
{
    unsigned t = 0;
    if (lfac_cbor_walk(c->d, c->len, &c->pos, &t) != LFAC_OK) {
        c->bad = 1;
    }
}

static lfac_span *text_array(cur *c, size_t *n)
{
    lfac_cbor_item it = head(c);
    lfac_span *v;
    size_t i;

    *n = 0;
    if (c->bad || it.major != 4 || it.indefinite || it.arg > c->len - c->pos) {
        c->bad = 1;
        return NULL;
    }
    v = calloc((size_t)it.arg + 1, sizeof *v);
    if (v == NULL) {
        c->bad = 2;
        return NULL;
    }
    for (i = 0; i < it.arg && !c->bad; i++) {
        v[i] = str(c, 3);
    }
    *n = (size_t)it.arg;
    return v;
}

static lfac_status decode(const uint8_t *body, size_t body_len, lfac_meta *m,
                          void **storage_out)
{
    storage *s;
    unsigned tags = 0;
    cur c;
    uint64_t pairs, i, j, n;
    lfac_status st;

    memset(m, 0, sizeof *m);
    *storage_out = NULL;
    st = lfac_meta_wellformed(body, body_len, &tags);
    if (st != LFAC_OK) {
        return st;
    }
    s = calloc(1, sizeof *s);
    if (s == NULL) {
        return LFAC_ERR_NOMEM;
    }
    *storage_out = s;
    /* Decode from the deterministic form, so that only one shape of each
     * value has to be handled here. */
    st = lfac_meta_canonical(body, body_len, &s->canon);
    if (st != LFAC_OK) {
        return st;
    }
    if (tags != 0) {
        return LFAC_ERR_META_TYPE; /* A.5: no tags */
    }

    memset(&c, 0, sizeof c);
    c.d = s->canon.p;
    c.len = s->canon.len;
    pairs = map_count(&c);
    s->extra = calloc((size_t)pairs + 1, sizeof *s->extra);
    if (s->extra == NULL) {
        return LFAC_ERR_NOMEM;
    }
    m->extra = s->extra;

    for (i = 0; i < pairs && !c.bad; i++) {
        lfac_span k = str(&c, 3);
        if (c.bad) {
            break;
        }
        if (key_is(k, "title")) {
            m->title = str(&c, 3), m->present |= LFAC_META_TITLE;
        } else if (key_is(k, "subtitle")) {
            m->subtitle = str(&c, 3), m->present |= LFAC_META_SUBTITLE;
        } else if (key_is(k, "publisher")) {
            m->publisher = str(&c, 3), m->present |= LFAC_META_PUBLISHER;
        } else if (key_is(k, "language")) {
            m->language = str(&c, 3), m->present |= LFAC_META_LANGUAGE;
        } else if (key_is(k, "pubdate")) {
            m->pubdate = str(&c, 3), m->present |= LFAC_META_PUBDATE;
        } else if (key_is(k, "description")) {
            m->description = str(&c, 3), m->present |= LFAC_META_DESCRIPTION;
        } else if (key_is(k, "authors")) {
            m->authors = s->authors = text_array(&c, &m->n_authors);
            m->present |= LFAC_META_AUTHORS;
        } else if (key_is(k, "narrators")) {
            m->narrators = s->narrators = text_array(&c, &m->n_narrators);
            m->present |= LFAC_META_NARRATORS;
        } else if (key_is(k, "ids")) {
            n = map_count(&c);
            if (!c.bad && n > (c.len - c.pos) / 2) {
                c.bad = 1;
            }
            if (!c.bad) {
                s->ids = calloc((size_t)n + 1, sizeof *s->ids);
                if (s->ids == NULL) {
                    return LFAC_ERR_NOMEM;
                }
                for (j = 0; j < n && !c.bad; j++) {
                    s->ids[j].key = str(&c, 3);
                    s->ids[j].value = str(&c, 3);
                }
                m->ids = s->ids;
                m->n_ids = (size_t)n;
                m->present |= LFAC_META_IDS;
            }
        } else if (key_is(k, "series")) {
            n = map_count(&c);
            for (j = 0; j < n && !c.bad; j++) {
                lfac_span ik = str(&c, 3);
                if (key_is(ik, "name")) {
                    m->series_name = str(&c, 3);
                } else if (key_is(ik, "index")) {
                    m->series_index = flt(&c);
                } else {
                    skip(&c);
                }
            }
            m->present |= LFAC_META_SERIES;
        } else if (key_is(k, "cover_thumb")) {
            m->cover_thumb = str(&c, 2), m->present |= LFAC_META_COVER_THUMB;
        } else if (key_is(k, "cover_ref")) {
            n = map_count(&c);
            for (j = 0; j < n && !c.bad; j++) {
                lfac_span ik = str(&c, 3);
                if (key_is(ik, "len")) {
                    lfac_cbor_item it = head(&c);
                    if (it.major != 0) {
                        c.bad = 1;
                    }
                    m->cover_len = it.arg;
                } else if (key_is(ik, "hash")) {
                    lfac_span h = str(&c, 2);
                    if (!c.bad && h.n == 8) {
                        memcpy(m->cover_hash, h.p, 8);
                    } else {
                        c.bad = 1; /* bstr(8), A.5 */
                    }
                } else {
                    skip(&c);
                }
            }
            m->present |= LFAC_META_COVER_REF;
        } else if (key_is(k, "loudness")) {
            n = map_count(&c);
            for (j = 0; j < n && !c.bad; j++) {
                lfac_span ik = str(&c, 3);
                if (key_is(ik, "i_lufs")) {
                    m->i_lufs = flt(&c);
                } else if (key_is(ik, "lra")) {
                    m->lra = flt(&c);
                } else if (key_is(ik, "tp_dbfs")) {
                    m->tp_dbfs = flt(&c);
                } else {
                    skip(&c);
                }
            }
            m->present |= LFAC_META_LOUDNESS;
        } else if (key_is(k, "speed_hint")) {
            n = map_count(&c);
            for (j = 0; j < n && !c.bad; j++) {
                lfac_span ik = str(&c, 3);
                if (key_is(ik, "min")) {
                    m->speed_min = flt(&c);
                } else if (key_is(ik, "max")) {
                    m->speed_max = flt(&c);
                } else {
                    skip(&c);
                }
            }
            m->present |= LFAC_META_SPEED_HINT;
        } else {
            /* Unknown: preserved and ignored (A.5). */
            size_t start = c.pos;
            skip(&c);
            m->extra[m->n_extra].key = k;
            m->extra[m->n_extra].value.p = c.d + start;
            m->extra[m->n_extra].value.n = c.pos - start;
            m->n_extra++;
        }
    }
    if (c.bad == 2) {
        return LFAC_ERR_NOMEM;
    }
    return c.bad ? LFAC_ERR_META_TYPE : LFAC_OK;
}

lfac_status lfac_meta_decode(const uint8_t *body, size_t body_len, lfac_meta *m,
                             void **storage_out)
{
    lfac_status st = decode(body, body_len, m, storage_out);
    if (st != LFAC_OK) {
        /* Nothing half-decoded is handed back. */
        lfac_meta_free(m, *storage_out);
        *storage_out = NULL;
    }
    return st;
}

void lfac_meta_free(lfac_meta *m, void *storage_in)
{
    storage *s = storage_in;
    if (s != NULL) {
        lfac_buf_free(&s->canon);
        free(s->authors);
        free(s->narrators);
        free(s->ids);
        free(s->extra);
        free(s);
    }
    memset(m, 0, sizeof *m);
}
