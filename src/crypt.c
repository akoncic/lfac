/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "crypt.h"

#include <string.h>

void lfac_cipher_init(lfac_cipher *c, const uint8_t key[16])
{
    AES_init_ctx(&c->aes, key);
}

void lfac_ctr_xor(lfac_cipher *c, const uint8_t nonce[8], uint64_t sequence, uint32_t byte_off,
                  uint8_t *data, size_t n)
{
    uint32_t j = byte_off / 16;
    size_t skip = byte_off % 16, done = 0;

    while (done < n) {
        uint8_t block[16];
        size_t i, take = 16 - skip;
        int b;

        if (take > n - done) {
            take = n - done;
        }
        memcpy(block, nonce, 8);
        for (b = 0; b < 6; b++) {
            block[8 + b] = (uint8_t)(sequence >> (8 * (5 - b)));
        }
        block[14] = (uint8_t)(j >> 8);
        block[15] = (uint8_t)j;
        AES_ECB_encrypt(&c->aes, block);
        for (i = 0; i < take; i++) {
            data[done + i] ^= block[skip + i];
        }
        done += take;
        skip = 0;
        j++;
    }
}

uint64_t lfac_chunk_sequence(unsigned domain, unsigned segment, uint32_t chapter)
{
    return ((uint64_t)1 << 47) | ((uint64_t)(domain & 0x7Fu) << 40) |
           ((uint64_t)(segment & 0xFFu) << 32) | chapter;
}

void lfac_chunk_xor(lfac_cipher *c, const uint8_t nonce[8], unsigned domain, uint32_t chapter,
                    uint64_t chunk_off, uint8_t *data, size_t n)
{
    size_t done = 0;

    while (done < n) {
        const uint64_t at = chunk_off + done;
        const uint32_t in_seg = (uint32_t)(at % LFAC_SEGMENT_LEN);
        size_t take = LFAC_SEGMENT_LEN - in_seg;

        if (take > n - done) {
            take = n - done;
        }
        lfac_ctr_xor(c, nonce, lfac_chunk_sequence(domain, (unsigned)(at / LFAC_SEGMENT_LEN), chapter),
                     in_seg, data + done, take);
        done += take;
    }
}
