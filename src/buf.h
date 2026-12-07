/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * A growable byte buffer for building section bodies.
 *
 * A failed allocation sets `failed` and turns every later append into a
 * no-op, so a builder can append freely and check once at the end.
 */
#ifndef LFAC_SRC_BUF_H
#define LFAC_SRC_BUF_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct lfac_buf {
    uint8_t *p;
    size_t len;
    size_t cap;
    int failed;
} lfac_buf;

static inline void lfac_buf_put(lfac_buf *b, const void *src, size_t n)
{
    if (b->failed || n == 0) {
        return;
    }
    if (n > SIZE_MAX - b->len) {
        b->failed = 1;
        return;
    }
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        uint8_t *grown;
        while (cap < b->len + n) {
            if (cap > SIZE_MAX / 2) {
                cap = b->len + n;
                break;
            }
            cap *= 2;
        }
        grown = realloc(b->p, cap);
        if (grown == NULL) {
            b->failed = 1;
            return;
        }
        b->p = grown;
        b->cap = cap;
    }
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static inline void lfac_buf_put_u8(lfac_buf *b, uint8_t v)
{
    lfac_buf_put(b, &v, 1);
}

static inline void lfac_buf_zeros(lfac_buf *b, size_t n)
{
    static const uint8_t z[16] = {0};
    while (n > 0) {
        size_t k = n < sizeof z ? n : sizeof z;
        lfac_buf_put(b, z, k);
        n -= k;
    }
}

static inline void lfac_buf_free(lfac_buf *b)
{
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

#endif /* LFAC_SRC_BUF_H */
