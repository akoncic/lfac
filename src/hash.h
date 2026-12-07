/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Checksums used by the container (A.1).
 */
#ifndef LFAC_SRC_HASH_H
#define LFAC_SRC_HASH_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac_read.h"

/*
 * CRC-32/ISO-HDLC, the zlib variant: polynomial 0x04C11DB7, reflected in
 * and out, initial value 0xFFFFFFFF, final XOR 0xFFFFFFFF. Check value
 * over "123456789" is 0xCBF43926 (A.1). Used for the fixed header only
 * (A.3).
 */
uint32_t lfac_crc32(const uint8_t *p, size_t n);

/*
 * xxHash64 with seed 0, which A.1 fixes for every xxHash64 in the format.
 * The seed is not a parameter here so that no caller can get it wrong.
 * The result is the integer value: FOOT stores it little-endian, and
 * META.cover_ref.hash stores it in canonical big-endian form (A.1).
 */
uint64_t lfac_xxh64(const uint8_t *p, size_t n);

/*
 * The same hash over a byte range of a source, read in bounded pieces.
 * FOOT record 0x02 hashes whole sections and the whole file up to the
 * footer (A.13), which can be far larger than memory should hold.
 */
lfac_status lfac_xxh64_source(const lfac_source *src, uint64_t off, uint64_t len,
                              uint64_t *out);

/*
 * The same hash fed in pieces. The writer hashes each section, and the
 * whole file up to the footer, as the bytes go out.
 */
typedef struct lfac_xxh64_stream lfac_xxh64_stream;
lfac_xxh64_stream *lfac_xxh64_stream_new(void);
void lfac_xxh64_stream_update(lfac_xxh64_stream *s, const void *p, size_t n);
uint64_t lfac_xxh64_stream_digest(const lfac_xxh64_stream *s);
void lfac_xxh64_stream_free(lfac_xxh64_stream *s);

#endif /* LFAC_SRC_HASH_H */
