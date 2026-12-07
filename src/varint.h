/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * LEB128 unsigned varints under A.1's bounds. Varints appear only inside
 * decompressed chunk bodies (A.8, A.9).
 */
#ifndef LFAC_SRC_VARINT_H
#define LFAC_SRC_VARINT_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"

#define LFAC_VARINT_MAX_LEN 5 /* A.1: at most 5 bytes */

/*
 * Write v in shortest form. out must have room for LFAC_VARINT_MAX_LEN
 * bytes. Returns the number of bytes written, 1 to 5.
 */
size_t lfac_varint_encode(uint32_t v, uint8_t *out);

/*
 * Read one varint from p, which has avail bytes. On LFAC_OK, *value holds
 * the result and *used the bytes consumed. On any error neither is
 * written. A.1 requires rejection of all three violations: over 5 bytes,
 * a value at or above 2^32, and a padded (non-shortest) encoding.
 */
lfac_status lfac_varint_decode(const uint8_t *p, size_t avail, uint32_t *value,
                               size_t *used);

#endif /* LFAC_SRC_VARINT_H */
