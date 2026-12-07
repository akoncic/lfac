/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Little-endian load and store helpers (A.1).
 *
 * Every multi-byte integer in the file is read and written through these,
 * one byte at a time. Structs are never laid over the file buffer: that
 * would depend on host byte order, padding and alignment, and A.9's SYNC
 * descriptors are unaligned by design.
 */
#ifndef LFAC_SRC_LE_H
#define LFAC_SRC_LE_H

#include <stdint.h>

static inline uint16_t lfac_load_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t lfac_load_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t lfac_load_le64(const uint8_t *p)
{
    return (uint64_t)lfac_load_le32(p) | ((uint64_t)lfac_load_le32(p + 4) << 32);
}

static inline void lfac_store_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline void lfac_store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static inline void lfac_store_le64(uint8_t *p, uint64_t v)
{
    lfac_store_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    lfac_store_le32(p + 4, (uint32_t)(v >> 32));
}

#endif /* LFAC_SRC_LE_H */
