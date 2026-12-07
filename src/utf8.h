/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * UTF-8 validation (A.1: strings are UTF-8 without a byte-order mark).
 */
#ifndef LFAC_SRC_UTF8_H
#define LFAC_SRC_UTF8_H

#include <stddef.h>
#include <stdint.h>

/*
 * Returns 1 if p[0..n) is well-formed UTF-8: no overlong forms, no
 * surrogates, nothing above U+10FFFF. This is the Unicode definition, not
 * a looser one, because a decoder downstream may be strict.
 */
static inline int lfac_utf8_valid(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];
        size_t need, k;
        uint32_t cp, min;

        if (b < 0x80) {
            i++;
            continue;
        }
        if ((b & 0xE0u) == 0xC0u) {
            need = 1, cp = b & 0x1Fu, min = 0x80;
        } else if ((b & 0xF0u) == 0xE0u) {
            need = 2, cp = b & 0x0Fu, min = 0x800;
        } else if ((b & 0xF8u) == 0xF0u) {
            need = 3, cp = b & 0x07u, min = 0x10000;
        } else {
            return 0;
        }
        if (n - i - 1 < need) {
            return 0;
        }
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xC0u) != 0x80u) {
                return 0;
            }
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        if (cp < min || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return 0;
        }
        i += need + 1;
    }
    return 1;
}

/* Returns 1 if the string starts with U+FEFF, encoded EF BB BF. */
static inline int lfac_utf8_has_bom(const uint8_t *p, size_t n)
{
    return n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF;
}

#endif /* LFAC_SRC_UTF8_H */
