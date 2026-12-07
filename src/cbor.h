/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * CBOR for META (A.5), hand-written.
 *
 * META is RFC 8949 section 4.2.1 core deterministic encoding with one
 * deviation, D1: every float is binary64. A generic library in canonical
 * mode picks the shortest float width and so does not produce conforming
 * META, which is why this is not a dependency.
 */
#ifndef LFAC_SRC_CBOR_H
#define LFAC_SRC_CBOR_H

#include "buf.h"
#include "lfac/lfac.h"

/* Nesting deeper than this is refused. The format's own structures nest
 * three deep. The limit bounds recursion on hostile input, and it is part
 * of the packaging-input rejection rule: every writer must reject the same
 * inputs, so the Python writer in tests/gen uses the same number. */
#define LFAC_CBOR_MAX_DEPTH 64

/* ---- encoding ---- */

void lfac_cbor_head(lfac_buf *b, unsigned major, uint64_t arg); /* shortest form */
void lfac_cbor_uint(lfac_buf *b, uint64_t v);
void lfac_cbor_bstr(lfac_buf *b, const uint8_t *p, size_t n);
void lfac_cbor_tstr(lfac_buf *b, const uint8_t *p, size_t n);
void lfac_cbor_float64(lfac_buf *b, double v); /* D1: always binary64 */

/*
 * A map under construction. Pairs are appended in any order and written
 * out sorted by the bytes of their encoded keys (A.5).
 */
typedef struct lfac_cbor_pair {
    size_t key_off, key_len, val_off, val_len; /* into scratch */
} lfac_cbor_pair;

typedef struct lfac_cbor_map {
    lfac_buf scratch;
    lfac_cbor_pair *v;
    size_t n, cap;
    size_t open_key, open_val; /* offsets of the pair being appended */
    int failed;
} lfac_cbor_map;

/* Append a pair: call key(), write the key to scratch, call value(), write
 * the value, call end(). */
void lfac_cbor_map_key(lfac_cbor_map *m);
void lfac_cbor_map_value(lfac_cbor_map *m);
void lfac_cbor_map_end(lfac_cbor_map *m);
/* Write the finished map to out. A repeated key is LFAC_ERR_CBOR. Frees
 * the map either way. */
lfac_status lfac_cbor_map_emit(lfac_cbor_map *m, lfac_buf *out);

/* ---- decoding ---- */

typedef struct lfac_cbor_item {
    unsigned major;
    unsigned info;
    uint64_t arg;   /* the argument; undefined when indefinite */
    int indefinite;
    size_t head_len;
} lfac_cbor_item;

/* Decode the head at d[pos]. LFAC_ERR_CBOR if truncated or reserved. */
lfac_status lfac_cbor_read_head(const uint8_t *d, size_t len, size_t pos,
                                lfac_cbor_item *out);

/*
 * Walk one well-formed item starting at *pos and advance past it.
 * Well-formed is RFC 8949's term: indefinite lengths are allowed and text
 * need not be valid UTF-8. *tags is incremented for every tag met, at any
 * depth.
 */
lfac_status lfac_cbor_walk(const uint8_t *d, size_t len, size_t *pos, unsigned *tags);

/*
 * Re-encode one item, already known to be well-formed, in LFAC
 * deterministic form: shortest heads, definite lengths, map keys sorted,
 * every float binary64. Appends to out and advances *pos.
 */
lfac_status lfac_cbor_canonical(const uint8_t *d, size_t len, size_t *pos, lfac_buf *out);

#endif /* LFAC_SRC_CBOR_H */
