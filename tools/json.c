/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "json.h"

#include <math.h>

#define JSON_MAX_DEPTH 32 /* a packaging input nests five deep */

typedef struct parser {
    arena *a;
    const uint8_t *p;
    size_t len, pos;
    const char *error;
} parser;

static json_value *value(parser *ps, int depth);

static json_value *bad(parser *ps, const char *msg)
{
    if (ps->error == NULL) {
        ps->error = msg;
    }
    return NULL;
}

static void skip_ws(parser *ps)
{
    while (ps->pos < ps->len && (ps->p[ps->pos] == ' ' || ps->p[ps->pos] == '\t' ||
                                 ps->p[ps->pos] == '\n' || ps->p[ps->pos] == '\r')) {
        ps->pos++;
    }
}

static int peek(const parser *ps)
{
    return ps->pos < ps->len ? ps->p[ps->pos] : -1;
}

static json_value *node(parser *ps, json_type t)
{
    json_value *v = arena_alloc(ps->a, sizeof *v);
    if (v == NULL) {
        return bad(ps, "out of memory");
    }
    v->type = t;
    return v;
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int hex4(parser *ps, unsigned *out)
{
    unsigned v = 0;
    int i;
    if (ps->len - ps->pos < 4) {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        int c = ps->p[ps->pos + (size_t)i];
        v <<= 4;
        if (is_digit(c)) {
            v |= (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= (unsigned)(c - 'A' + 10);
        } else {
            return 0;
        }
    }
    ps->pos += 4;
    *out = v;
    return 1;
}

static size_t put_utf8(uint8_t *dst, unsigned cp)
{
    if (cp < 0x80) {
        dst[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        dst[0] = (uint8_t)(0xC0 | (cp >> 6));
        dst[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        dst[0] = (uint8_t)(0xE0 | (cp >> 12));
        dst[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    dst[0] = (uint8_t)(0xF0 | (cp >> 18));
    dst[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    dst[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    dst[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

static json_value *string(parser *ps)
{
    json_value *v = node(ps, JSON_STRING);
    uint8_t *out;
    size_t n = 0;

    if (v == NULL) {
        return NULL;
    }
    ps->pos++; /* the opening quote */
    /* The decoded form is never longer than the source text. */
    out = arena_alloc(ps->a, ps->len - ps->pos + 1);
    if (out == NULL) {
        return bad(ps, "out of memory");
    }
    for (;;) {
        int c = peek(ps);
        if (c < 0) {
            return bad(ps, "unterminated string");
        }
        ps->pos++;
        if (c == '"') {
            break;
        }
        if (c < 0x20) {
            return bad(ps, "control character in a string");
        }
        if (c != '\\') {
            out[n++] = (uint8_t)c;
            continue;
        }
        c = peek(ps);
        ps->pos++;
        switch (c) {
        case '"': out[n++] = '"'; break;
        case '\\': out[n++] = '\\'; break;
        case '/': out[n++] = '/'; break;
        case 'b': out[n++] = '\b'; break;
        case 'f': out[n++] = '\f'; break;
        case 'n': out[n++] = '\n'; break;
        case 'r': out[n++] = '\r'; break;
        case 't': out[n++] = '\t'; break;
        case 'u': {
            unsigned cp, lo;
            if (!hex4(ps, &cp)) {
                return bad(ps, "bad \\u escape");
            }
            if (cp >= 0xD800 && cp <= 0xDBFF && ps->len - ps->pos >= 6 &&
                ps->p[ps->pos] == '\\' && ps->p[ps->pos + 1] == 'u') {
                /* A high surrogate followed by another escape: a pair if
                 * the second is a low surrogate. */
                size_t save = ps->pos;
                ps->pos += 2;
                if (hex4(ps, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else {
                    ps->pos = save;
                }
            }
            if (cp >= 0xD800 && cp <= 0xDFFF) {
                /* A lone surrogate. It is valid JSON and has no UTF-8
                 * form, so the string is kept and marked. */
                v->bad_unicode = 1;
            } else {
                n += put_utf8(out + n, cp);
            }
            break;
        }
        default:
            return bad(ps, "bad escape in a string");
        }
    }
    v->str = out;
    v->str_len = n;
    return v;
}

static json_value *number(parser *ps)
{
    json_value *v;
    size_t start = ps->pos, i;
    int is_float = 0;
    char *tok;

    /* -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)? and nothing else. */
    if (peek(ps) == '-') {
        ps->pos++;
    }
    if (peek(ps) == '0') {
        ps->pos++;
    } else if (is_digit(peek(ps))) {
        while (is_digit(peek(ps))) {
            ps->pos++;
        }
    } else {
        return bad(ps, "bad number");
    }
    if (peek(ps) == '.') {
        is_float = 1;
        ps->pos++;
        if (!is_digit(peek(ps))) {
            return bad(ps, "bad number");
        }
        while (is_digit(peek(ps))) {
            ps->pos++;
        }
    }
    if (peek(ps) == 'e' || peek(ps) == 'E') {
        is_float = 1;
        ps->pos++;
        if (peek(ps) == '+' || peek(ps) == '-') {
            ps->pos++;
        }
        if (!is_digit(peek(ps))) {
            return bad(ps, "bad number");
        }
        while (is_digit(peek(ps))) {
            ps->pos++;
        }
    }

    v = node(ps, is_float ? JSON_FLOAT : JSON_INT);
    tok = arena_alloc(ps->a, ps->pos - start + 1);
    if (v == NULL || tok == NULL) {
        return bad(ps, "out of memory");
    }
    memcpy(tok, ps->p + start, ps->pos - start);
    /* strtod rounds correctly and reads the "C" locale's decimal point,
     * which is the one JSON uses. The tools never call setlocale. */
    v->number = strtod(tok, NULL);
    if (!is_float) {
        i = 0;
        if (tok[0] == '-') {
            v->negative = 1;
            i = 1;
        }
        for (; tok[i] != '\0'; i++) {
            unsigned digit = (unsigned)(tok[i] - '0');
            if (v->magnitude > (UINT64_MAX - digit) / 10u) {
                v->overflow = 1;
                break;
            }
            v->magnitude = v->magnitude * 10u + digit;
        }
        if (v->magnitude == 0 && !v->overflow) {
            v->negative = 0; /* -0 is 0 */
        }
    }
    return v;
}

static int literal(parser *ps, const char *word)
{
    size_t n = strlen(word);
    if (ps->len - ps->pos < n || memcmp(ps->p + ps->pos, word, n) != 0) {
        return 0;
    }
    ps->pos += n;
    return 1;
}

/* Collect members in a malloc'd list while parsing, then move them to the
 * arena, which cannot grow an allocation in place. */
static json_value *container(parser *ps, int depth, int is_object)
{
    json_value *v = node(ps, is_object ? JSON_OBJECT : JSON_ARRAY);
    json_value **items = NULL, **keys = NULL;
    size_t n = 0, cap = 0, i;
    const int close = is_object ? '}' : ']';

    if (v == NULL) {
        return NULL;
    }
    ps->pos++; /* the opening bracket */
    skip_ws(ps);
    if (peek(ps) == close) {
        ps->pos++;
        return v;
    }
    for (;;) {
        json_value *k = NULL, *item;

        skip_ws(ps);
        if (is_object) {
            if (peek(ps) != '"') {
                bad(ps, "expected a string key");
                goto fail;
            }
            k = string(ps);
            if (k == NULL) {
                goto fail;
            }
            for (i = 0; i < n; i++) {
                if (keys[i]->str_len == k->str_len &&
                    memcmp(keys[i]->str, k->str, k->str_len) == 0 &&
                    keys[i]->bad_unicode == k->bad_unicode) {
                    /* With two values for one key, the result would depend
                     * on the parser. */
                    bad(ps, "duplicate key");
                    goto fail;
                }
            }
            skip_ws(ps);
            if (peek(ps) != ':') {
                bad(ps, "expected ':'");
                goto fail;
            }
            ps->pos++;
        }
        item = value(ps, depth + 1);
        if (item == NULL) {
            goto fail;
        }
        if (n == cap) {
            json_value **gi, **gk;
            cap = cap ? 2 * cap : 8;
            gi = realloc(items, cap * sizeof *gi);
            if (gi == NULL) {
                bad(ps, "out of memory");
                goto fail;
            }
            items = gi;
            gk = realloc(keys, cap * sizeof *gk);
            if (gk == NULL) {
                bad(ps, "out of memory");
                goto fail;
            }
            keys = gk;
        }
        items[n] = item;
        keys[n] = k;
        n++;

        skip_ws(ps);
        if (peek(ps) == ',') {
            ps->pos++;
            continue;
        }
        if (peek(ps) == close) {
            ps->pos++;
            break;
        }
        bad(ps, "expected ',' or a closing bracket");
        goto fail;
    }

    v->items = arena_alloc(ps->a, n * sizeof *v->items);
    v->keys = arena_alloc(ps->a, n * sizeof *v->keys);
    if (v->items == NULL || v->keys == NULL) {
        bad(ps, "out of memory");
        goto fail;
    }
    memcpy(v->items, items, n * sizeof *items);
    memcpy(v->keys, keys, n * sizeof *keys);
    v->count = n;
    free(items);
    free(keys);
    return v;

fail:
    free(items);
    free(keys);
    return NULL;
}

static json_value *value(parser *ps, int depth)
{
    int c;

    if (depth > JSON_MAX_DEPTH) {
        return bad(ps, "nested too deeply");
    }
    skip_ws(ps);
    c = peek(ps);
    if (c == '{') {
        return container(ps, depth, 1);
    }
    if (c == '[') {
        return container(ps, depth, 0);
    }
    if (c == '"') {
        return string(ps);
    }
    if (c == '-' || is_digit(c)) {
        return number(ps);
    }
    if (literal(ps, "true") || literal(ps, "false")) {
        json_value *v = node(ps, JSON_BOOL);
        if (v != NULL) {
            v->boolean = ps->p[ps->pos - 2] == 'u'; /* tr[u]e, fal[s]e */
        }
        return v;
    }
    if (literal(ps, "null")) {
        return node(ps, JSON_NULL);
    }
    return bad(ps, "unexpected character");
}

json_value *json_parse(arena *a, const uint8_t *text, size_t len, const char **error)
{
    parser ps;
    json_value *v;

    memset(&ps, 0, sizeof ps);
    ps.a = a;
    ps.p = text;
    ps.len = len;
    v = value(&ps, 0);
    if (v != NULL) {
        skip_ws(&ps);
        if (ps.pos != ps.len) {
            v = bad(&ps, "text after the JSON value");
        }
    }
    *error = ps.error;
    return v;
}

json_value *json_get(const json_value *object, const char *key)
{
    size_t n = strlen(key), i;
    for (i = 0; i < object->count; i++) {
        const json_value *k = object->keys[i];
        if (k->str_len == n && !k->bad_unicode && memcmp(k->str, key, n) == 0) {
            return object->items[i]->type == JSON_NULL ? NULL : object->items[i];
        }
    }
    return NULL;
}
