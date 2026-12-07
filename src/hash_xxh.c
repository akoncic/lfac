/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * XXH64 wrapper over the vendored single-header xxHash. This is the only
 * file that includes that header, so the third-party code stays out of the
 * project's warning set (see CMakeLists.txt).
 */
#define XXH_INLINE_ALL
#include "xxhash.h"

#include <stdlib.h>

#include "hash.h"

#define HASH_WINDOW 65536u

uint64_t lfac_xxh64(const uint8_t *p, size_t n)
{
    /* Seed 0 is mandatory for every xxHash64 in the format (A.1). */
    return (uint64_t)XXH64(p, n, 0);
}

lfac_status lfac_xxh64_source(const lfac_source *src, uint64_t off, uint64_t len,
                              uint64_t *out)
{
    XXH64_state_t state;
    uint8_t *win;
    lfac_status st = LFAC_OK;

    /* Check the whole range first, so a bad range is refused before any
     * work and off + len cannot wrap below. */
    if (off > src->size || len > src->size - off) {
        return LFAC_ERR_TRUNCATED;
    }
    win = malloc(HASH_WINDOW);
    if (win == NULL) {
        return LFAC_ERR_NOMEM;
    }
    XXH64_reset(&state, 0);
    while (len > 0) {
        size_t n = len < HASH_WINDOW ? (size_t)len : HASH_WINDOW;
        st = lfac_source_read(src, off, win, n);
        if (st != LFAC_OK) {
            break;
        }
        XXH64_update(&state, win, n);
        off += n;
        len -= n;
    }
    free(win);
    if (st == LFAC_OK) {
        *out = (uint64_t)XXH64_digest(&state);
    }
    return st;
}

struct lfac_xxh64_stream {
    XXH64_state_t state;
};

lfac_xxh64_stream *lfac_xxh64_stream_new(void)
{
    lfac_xxh64_stream *s = malloc(sizeof *s);
    if (s != NULL) {
        XXH64_reset(&s->state, 0); /* seed 0 (A.1) */
    }
    return s;
}

void lfac_xxh64_stream_update(lfac_xxh64_stream *s, const void *p, size_t n)
{
    XXH64_update(&s->state, p, n);
}

uint64_t lfac_xxh64_stream_digest(const lfac_xxh64_stream *s)
{
    return (uint64_t)XXH64_digest(&s->state);
}

void lfac_xxh64_stream_free(lfac_xxh64_stream *s)
{
    free(s);
}
