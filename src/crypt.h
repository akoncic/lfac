/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * AES-128-CTR under A.6's counter block. Not installed.
 *
 * The counter block is nonce (8) || sequence as u48 big-endian (6) ||
 * j as u16 big-endian (2): three separate fields, never one 128-bit
 * integer. So the keystream is made here one block at a time from a
 * constructed counter, with single-block ECB. No library CTR mode is
 * used: those increment the whole block and carry out of j into the
 * sequence field.
 */
#ifndef LFAC_SRC_CRYPT_H
#define LFAC_SRC_CRYPT_H

#include <stddef.h>
#include <stdint.h>

#include "aes.h"

#define LFAC_SEGMENT_LEN 1048576u /* A.8: one sequence value covers 1 MiB of a chunk */

typedef struct lfac_cipher {
    struct AES_ctx aes;
} lfac_cipher;

void lfac_cipher_init(lfac_cipher *c, const uint8_t key[16]);

/*
 * XOR n bytes with the keystream of one sequence value, starting byte_off
 * bytes into it. byte_off + n must not pass 1 MiB: j is 16 bits, and the
 * caller starts a new sequence value there.
 */
void lfac_ctr_xor(lfac_cipher *c, const uint8_t nonce[8], uint64_t sequence, uint32_t byte_off,
                  uint8_t *data, size_t n);

/* A.8: (1 << 47) | (domain << 40) | (seg << 32) | k. */
uint64_t lfac_chunk_sequence(unsigned domain, unsigned segment, uint32_t chapter);

/*
 * XOR n bytes of a chunk, starting chunk_off bytes into it. The whole
 * counter block is rebuilt at every 1 MiB segment boundary, with j back
 * at 0.
 */
void lfac_chunk_xor(lfac_cipher *c, const uint8_t nonce[8], unsigned domain, uint32_t chapter,
                    uint64_t chunk_off, uint8_t *data, size_t n);

#endif /* LFAC_SRC_CRYPT_H */
