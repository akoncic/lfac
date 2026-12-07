/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * A strict JSON reader for packaging inputs (docs/packaging-input.md).
 *
 * Strict because both writers must reject exactly the same inputs: no
 * NaN or Infinity, no repeated keys, no trailing text. Integers and floats
 * are kept apart by how they are written, since the document says "no
 * field is written as a string to hold a number" and a field that wants an
 * integer does not accept 1.0.
 */
#ifndef LFAC_TOOLS_JSON_H
#define LFAC_TOOLS_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

typedef enum json_type {
    JSON_NULL,
    JSON_BOOL,
    JSON_INT,   /* written with no fraction and no exponent */
    JSON_FLOAT,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} json_type;

typedef struct json_value json_value;
struct json_value {
    json_type type;
    int boolean;

    /* JSON_INT: sign and magnitude. overflow is set when the magnitude
     * does not fit 64 bits. */
    int negative;
    int overflow;
    uint64_t magnitude;
    /* JSON_INT and JSON_FLOAT: the token as a double, correctly rounded. */
    double number;

    /* JSON_STRING: decoded to UTF-8. Not NUL-safe: use str_len. A lone
     * surrogate from a \u escape has no UTF-8 form and sets bad_unicode. */
    const uint8_t *str;
    size_t str_len;
    int bad_unicode;

    /* JSON_ARRAY and JSON_OBJECT. For an object, keys[i] names items[i]. */
    json_value **items;
    json_value **keys; /* each a JSON_STRING */
    size_t count;
};

/* Parse text, which must already be valid UTF-8. Returns NULL and a fixed
 * message on any error. Everything is allocated from the arena. */
json_value *json_parse(arena *a, const uint8_t *text, size_t len, const char **error);

/* The member of an object with this ASCII key, or NULL. A member whose
 * value is null counts as absent: the packaging input treats the two the
 * same. */
json_value *json_get(const json_value *object, const char *key);

#endif /* LFAC_TOOLS_JSON_H */
