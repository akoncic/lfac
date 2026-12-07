/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "hash.h"

/* 0x04C11DB7 with its bits reversed, for the reflected algorithm (A.1). */
#define LFAC_CRC32_POLY_REFLECTED 0xEDB88320u

uint32_t lfac_crc32(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int bit;

    /* Bit at a time, no table. The only input in the format is the 60
     * header bytes (A.3), so speed is not a concern and a table would be
     * 1 KiB of constants to get wrong. */
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (bit = 0; bit < 8; bit++) {
            uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (LFAC_CRC32_POLY_REFLECTED & mask);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}
