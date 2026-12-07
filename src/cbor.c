/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "cbor.h"

#include <math.h>

/* ---- encoding ---------------------------------------------------------------- */

void lfac_cbor_head(lfac_buf *b, unsigned major, uint64_t arg)
{
    uint8_t h[9];
    size_t n, i;
    unsigned info;

    /* The shortest form that holds the argument (RFC 8949 4.2.1). */
    if (arg < 24) {
        lfac_buf_put_u8(b, (uint8_t)((major << 5) | arg));
        return;
    }
    if (arg <= 0xFFu) {
        info = 24, n = 1;
    } else if (arg <= 0xFFFFu) {
        info = 25, n = 2;
    } else if (arg <= 0xFFFFFFFFu) {
        info = 26, n = 4;
    } else {
        info = 27, n = 8;
    }
    h[0] = (uint8_t)((major << 5) | info);
    for (i = 0; i < n; i++) {
        h[1 + i] = (uint8_t)(arg >> (8 * (n - 1 - i))); /* big-endian */
    }
    lfac_buf_put(b, h, 1 + n);
}

void lfac_cbor_uint(lfac_buf *b, uint64_t v)
{
    lfac_cbor_head(b, 0, v);
}

void lfac_cbor_bstr(lfac_buf *b, const uint8_t *p, size_t n)
{
    lfac_cbor_head(b, 2, n);
    lfac_buf_put(b, p, n);
}

void lfac_cbor_tstr(lfac_buf *b, const uint8_t *p, size_t n)
{
    lfac_cbor_head(b, 3, n);
    lfac_buf_put(b, p, n);
}

static void put_double_bits(lfac_buf *b, uint64_t bits)
{
    uint8_t h[9];
    int i;
    h[0] = 0xFB; /* major 7, additional information 27 */
    for (i = 0; i < 8; i++) {
        h[1 + i] = (uint8_t)(bits >> (8 * (7 - i)));
    }
    lfac_buf_put(b, h, sizeof h);
}

void lfac_cbor_float64(lfac_buf *b, double v)
{
    uint64_t bits;
    /* The bit pattern is copied out, not computed, so -0.0 and NaN
     * payloads survive. The byte order is fixed by the shifts above and
     * does not depend on the host. */
    memcpy(&bits, &v, sizeof bits);
    put_double_bits(b, bits);
}

void lfac_cbor_map_key(lfac_cbor_map *m)
{
    m->open_key = m->scratch.len;
}

void lfac_cbor_map_value(lfac_cbor_map *m)
{
    m->open_val = m->scratch.len;
}

void lfac_cbor_map_end(lfac_cbor_map *m)
{
    if (m->n == m->cap) {
        size_t cap = m->cap ? 2 * m->cap : 16;
        lfac_cbor_pair *grown = realloc(m->v, cap * sizeof *grown);
        if (grown == NULL) {
            m->failed = 1;
            return;
        }
        m->v = grown;
        m->cap = cap;
    }
    m->v[m->n].key_off = m->open_key;
    m->v[m->n].key_len = m->open_val - m->open_key;
    m->v[m->n].val_off = m->open_val;
    m->v[m->n].val_len = m->scratch.len - m->open_val;
    m->n++;
}

/* qsort has no context argument in C11, so the comparator is given whole
 * pointers: each pair is rewritten to point into the finished scratch
 * buffer before sorting. */
typedef struct sort_pair {
    const uint8_t *key, *val;
    size_t key_len, val_len;
} sort_pair;

static int cmp_pair(const void *a, const void *b)
{
    const sort_pair *x = a, *y = b;
    size_t n = x->key_len < y->key_len ? x->key_len : y->key_len;
    int c = memcmp(x->key, y->key, n);
    if (c != 0) {
        return c;
    }
    /* Bytewise lexicographic order: a key that is a prefix of another
     * sorts first. */
    return x->key_len < y->key_len ? -1 : x->key_len > y->key_len;
}

lfac_status lfac_cbor_map_emit(lfac_cbor_map *m, lfac_buf *out)
{
    sort_pair *s = NULL;
    lfac_status st = LFAC_OK;
    size_t i;

    if (m->failed || m->scratch.failed) {
        st = LFAC_ERR_NOMEM;
        goto done;
    }
    if (m->n > 0) {
        s = malloc(m->n * sizeof *s);
        if (s == NULL) {
            st = LFAC_ERR_NOMEM;
            goto done;
        }
        for (i = 0; i < m->n; i++) {
            s[i].key = m->scratch.p + m->v[i].key_off;
            s[i].key_len = m->v[i].key_len;
            s[i].val = m->scratch.p + m->v[i].val_off;
            s[i].val_len = m->v[i].val_len;
        }
        qsort(s, m->n, sizeof *s, cmp_pair);
        for (i = 1; i < m->n; i++) {
            if (cmp_pair(&s[i - 1], &s[i]) == 0) {
                st = LFAC_ERR_CBOR; /* a map key given twice */
                goto done;
            }
        }
    }
    lfac_cbor_head(out, 5, m->n);
    for (i = 0; i < m->n; i++) {
        lfac_buf_put(out, s[i].key, s[i].key_len);
        lfac_buf_put(out, s[i].val, s[i].val_len);
    }
    if (out->failed) {
        st = LFAC_ERR_NOMEM;
    }

done:
    free(s);
    free(m->v);
    lfac_buf_free(&m->scratch);
    memset(m, 0, sizeof *m);
    return st;
}

/* ---- decoding ---------------------------------------------------------------- */

lfac_status lfac_cbor_read_head(const uint8_t *d, size_t len, size_t pos, lfac_cbor_item *it)
{
    size_t n, i;

    if (pos >= len) {
        return LFAC_ERR_CBOR;
    }
    it->major = d[pos] >> 5;
    it->info = d[pos] & 0x1Fu;
    it->indefinite = 0;
    it->arg = 0;
    it->head_len = 1;

    if (it->info < 24) {
        it->arg = it->info;
        return LFAC_OK;
    }
    if (it->info == 31) {
        it->indefinite = 1;
        return LFAC_OK;
    }
    if (it->info > 27) {
        return LFAC_ERR_CBOR; /* 28-30 are reserved */
    }
    n = (size_t)1 << (it->info - 24);
    if (len - pos - 1 < n) {
        return LFAC_ERR_CBOR;
    }
    for (i = 0; i < n; i++) {
        it->arg = (it->arg << 8) | d[pos + 1 + i];
    }
    it->head_len = 1 + n;
    return LFAC_OK;
}

static lfac_status walk(const uint8_t *d, size_t len, size_t *pos, unsigned *tags, int depth,
                        int allow_break, int *was_break)
{
    lfac_cbor_item it;
    lfac_status st;

    if (was_break != NULL) {
        *was_break = 0;
    }
    if (depth > LFAC_CBOR_MAX_DEPTH) {
        return LFAC_ERR_CBOR;
    }
    st = lfac_cbor_read_head(d, len, *pos, &it);
    if (st != LFAC_OK) {
        return st;
    }
    *pos += it.head_len;

    switch (it.major) {
    case 0:
    case 1:
        return it.indefinite ? LFAC_ERR_CBOR : LFAC_OK;

    case 2:
    case 3:
        if (!it.indefinite) {
            if (it.arg > len - *pos) {
                return LFAC_ERR_CBOR;
            }
            *pos += (size_t)it.arg;
            return LFAC_OK;
        }
        /* An indefinite string is a run of definite chunks of the same
         * major type, closed by a break. */
        for (;;) {
            lfac_cbor_item c;
            if (*pos < len && d[*pos] == 0xFF) {
                *pos += 1;
                return LFAC_OK;
            }
            st = lfac_cbor_read_head(d, len, *pos, &c);
            if (st != LFAC_OK || c.major != it.major || c.indefinite ||
                c.arg > len - *pos - c.head_len) {
                return LFAC_ERR_CBOR;
            }
            *pos += c.head_len + (size_t)c.arg;
        }

    case 4:
    case 5: {
        const unsigned per_entry = it.major == 4 ? 1u : 2u;
        if (!it.indefinite) {
            uint64_t left = it.arg;
            /* Each entry is at least one byte, so a count beyond the bytes
             * remaining is refused before looping on it. */
            if (left > (len - *pos) / per_entry) {
                return LFAC_ERR_CBOR;
            }
            for (left *= per_entry; left > 0; left--) {
                st = walk(d, len, pos, tags, depth + 1, 0, NULL);
                if (st != LFAC_OK) {
                    return st;
                }
            }
            return LFAC_OK;
        } else {
            unsigned parity = 0;
            for (;;) {
                int brk;
                st = walk(d, len, pos, tags, depth + 1, 1, &brk);
                if (st != LFAC_OK) {
                    return st;
                }
                if (brk) {
                    /* A map must not end on a key with no value. */
                    return parity == 0 ? LFAC_OK : LFAC_ERR_CBOR;
                }
                parity = (parity + 1) % per_entry;
            }
        }
    }

    case 6:
        if (it.indefinite) {
            return LFAC_ERR_CBOR;
        }
        *tags += 1;
        return walk(d, len, pos, tags, depth + 1, 0, NULL);

    default: /* major 7 */
        if (it.indefinite) {
            if (!allow_break) {
                return LFAC_ERR_CBOR; /* a break outside an indefinite item */
            }
            *was_break = 1;
            return LFAC_OK;
        }
        /* A two-byte simple value below 32 is not well-formed. */
        if (it.info == 24 && it.arg < 32) {
            return LFAC_ERR_CBOR;
        }
        return LFAC_OK;
    }
}

lfac_status lfac_cbor_walk(const uint8_t *d, size_t len, size_t *pos, unsigned *tags)
{
    return walk(d, len, pos, tags, 0, 0, NULL);
}

/* IEEE 754 half and single precision widened to double, exactly. */
static double half_to_double(unsigned h)
{
    unsigned exp = (h >> 10) & 0x1Fu;
    unsigned mant = h & 0x3FFu;
    double v;
    if (exp == 0) {
        v = ldexp((double)mant, -24);
    } else if (exp != 31) {
        v = ldexp((double)(mant + 1024u), (int)exp - 25);
    } else {
        v = mant == 0 ? (double)INFINITY : (double)NAN;
    }
    return (h & 0x8000u) ? -v : v;
}

static double single_to_double(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return (double)f;
}

static lfac_status canonical(const uint8_t *d, size_t len, size_t *pos, lfac_buf *out,
                             int depth)
{
    lfac_cbor_item it;
    lfac_status st = lfac_cbor_read_head(d, len, *pos, &it);

    if (st != LFAC_OK || depth > LFAC_CBOR_MAX_DEPTH) {
        return LFAC_ERR_CBOR;
    }
    *pos += it.head_len;

    switch (it.major) {
    case 0:
    case 1:
        lfac_cbor_head(out, it.major, it.arg);
        return LFAC_OK;

    case 2:
    case 3:
        if (!it.indefinite) {
            lfac_cbor_head(out, it.major, it.arg);
            lfac_buf_put(out, d + *pos, (size_t)it.arg);
            *pos += (size_t)it.arg;
            return LFAC_OK;
        } else {
            /* Join the chunks into one definite string. */
            lfac_buf joined = {0};
            while (d[*pos] != 0xFF) {
                lfac_cbor_item c;
                lfac_cbor_read_head(d, len, *pos, &c);
                lfac_buf_put(&joined, d + *pos + c.head_len, (size_t)c.arg);
                *pos += c.head_len + (size_t)c.arg;
            }
            *pos += 1;
            lfac_cbor_head(out, it.major, joined.len);
            lfac_buf_put(out, joined.p, joined.len);
            st = joined.failed ? LFAC_ERR_NOMEM : LFAC_OK;
            lfac_buf_free(&joined);
            return st;
        }

    case 4: {
        lfac_buf items = {0};
        uint64_t count = 0;
        for (;;) {
            if (it.indefinite ? d[*pos] == 0xFF : count == it.arg) {
                break;
            }
            st = canonical(d, len, pos, &items, depth + 1);
            if (st != LFAC_OK) {
                lfac_buf_free(&items);
                return st;
            }
            count++;
        }
        *pos += it.indefinite ? 1u : 0u;
        lfac_cbor_head(out, 4, count);
        lfac_buf_put(out, items.p, items.len);
        st = items.failed ? LFAC_ERR_NOMEM : LFAC_OK;
        lfac_buf_free(&items);
        return st;
    }

    case 5: {
        lfac_cbor_map m;
        uint64_t count = 0;
        memset(&m, 0, sizeof m);
        for (;;) {
            if (it.indefinite ? d[*pos] == 0xFF : count == it.arg) {
                break;
            }
            lfac_cbor_map_key(&m);
            st = canonical(d, len, pos, &m.scratch, depth + 1);
            if (st == LFAC_OK) {
                lfac_cbor_map_value(&m);
                st = canonical(d, len, pos, &m.scratch, depth + 1);
            }
            if (st != LFAC_OK) {
                lfac_buf dummy = {0};
                lfac_cbor_map_emit(&m, &dummy); /* frees the map */
                lfac_buf_free(&dummy);
                return st;
            }
            lfac_cbor_map_end(&m);
            count++;
        }
        *pos += it.indefinite ? 1u : 0u;
        return lfac_cbor_map_emit(&m, out);
    }

    case 6:
        lfac_cbor_head(out, 6, it.arg);
        return canonical(d, len, pos, out, depth + 1);

    default: /* major 7 */
        if (it.info == 25) {
            lfac_cbor_float64(out, half_to_double((unsigned)it.arg));
        } else if (it.info == 26) {
            lfac_cbor_float64(out, single_to_double((uint32_t)it.arg));
        } else if (it.info == 27) {
            put_double_bits(out, it.arg);
        } else {
            lfac_cbor_head(out, 7, it.arg); /* a simple value: false, true, null, ... */
        }
        return LFAC_OK;
    }
}

lfac_status lfac_cbor_canonical(const uint8_t *d, size_t len, size_t *pos, lfac_buf *out)
{
    return canonical(d, len, pos, out, 0);
}
