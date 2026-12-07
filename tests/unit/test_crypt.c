/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * The known-answer vectors of A.6 and A.8. These are the oracle for the
 * counter construction. A round trip is not one: a
 * construction that is wrong the same way in both directions round-trips,
 * and so does one that does nothing.
 */
#include <stdio.h>
#include <string.h>

#include "crypt.h"

static const uint8_t KEY[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static const uint8_t NONCE[8] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7};
static int failures;

static void expect(const char *what, const uint8_t *got, const uint8_t *want, size_t n)
{
    if (memcmp(got, want, n) != 0) {
        size_t i;
        printf("FAIL %s\n  got ", what);
        for (i = 0; i < n; i++) {
            printf("%02X ", got[i]);
        }
        printf("\n");
        failures++;
    }
}

int main(void)
{
    lfac_cipher c;
    uint8_t buf[40], zero[16];
    int i;

    lfac_cipher_init(&c, KEY);

    /* A.6: s = 593 096, a 40-byte payload 00 01 02 .. 27, scheme 0x01. */
    {
        static const uint8_t want[40] = {
            0x98, 0xB2, 0x1F, 0x94, 0xDF, 0xEE, 0x8A, 0xDB, 0x06, 0xD7, 0xCD, 0xB5, 0x3D, 0x16,
            0x1A, 0x3E, 0x28, 0xEF, 0xA7, 0x7D, 0xDC, 0x60, 0xDB, 0xA1, 0x89, 0x86, 0x32, 0xCB,
            0x2C, 0x88, 0xFF, 0x87, 0x86, 0x32, 0x3B, 0xFF, 0xCB, 0xAC, 0xF9, 0x7A};
        for (i = 0; i < 40; i++) {
            buf[i] = (uint8_t)i;
        }
        lfac_ctr_xor(&c, NONCE, 593096, 0, buf, 40);
        expect("A.6 audio vector", buf, want, 40);

        /* The same bytes reached in two calls: the block counter and the
         * offset inside a block both carry across. */
        for (i = 0; i < 40; i++) {
            buf[i] = (uint8_t)i;
        }
        lfac_ctr_xor(&c, NONCE, 593096, 0, buf, 21);
        lfac_ctr_xor(&c, NONCE, 593096, 21, buf + 21, 19);
        expect("A.6 audio vector, split", buf, want, 40);
    }

    /* A.8: the keystream is the ciphertext of 16 zero bytes. */
    {
        static const uint8_t k0[16] = {0xA7, 0xD5, 0xCD, 0xF0, 0x78, 0xD2, 0x49, 0x55,
                                       0x5B, 0xCE, 0xE6, 0x96, 0x76, 0x80, 0x3F, 0xDC};
        static const uint8_t k_last[16] = {0x92, 0x2D, 0x4F, 0x93, 0x26, 0x35, 0xF2, 0xD6,
                                           0xEE, 0x8A, 0x2E, 0x1B, 0xD8, 0xDF, 0x9F, 0xEA};
        static const uint8_t k_seg1[16] = {0x59, 0x35, 0xFC, 0xC2, 0x98, 0x7D, 0x2D, 0xB0,
                                           0xC0, 0xC6, 0x32, 0x70, 0x5B, 0x4B, 0x1C, 0xF8};
        static const uint8_t k_sync[16] = {0x8A, 0x76, 0x15, 0x30, 0xC9, 0xCD, 0x80, 0x1C,
                                           0xCF, 0x17, 0x06, 0x08, 0x59, 0x6E, 0x29, 0x24};
        /* The two wrong answers A.8 names for offset 1 048 576. */
        static const uint8_t carried[16] = {0x98, 0x65, 0x62, 0xAD, 0x2F, 0x46, 0x30, 0x3D,
                                            0x9D, 0xCD, 0x89, 0x71, 0xB2, 0xD6, 0x91, 0x15};
        uint8_t span[32];

        memset(zero, 0, 16);
        lfac_chunk_xor(&c, NONCE, 0, 3, 0, zero, 16);
        expect("TRSC k=3 seg 0 j 0", zero, k0, 16);
        memset(zero, 0, 16);
        lfac_chunk_xor(&c, NONCE, 0, 3, 1048560, zero, 16);
        expect("TRSC k=3 seg 0 j 65535", zero, k_last, 16);
        memset(zero, 0, 16);
        lfac_chunk_xor(&c, NONCE, 0, 3, 1048576, zero, 16);
        expect("TRSC k=3 seg 1 j 0", zero, k_seg1, 16);
        if (memcmp(zero, k0, 16) == 0 || memcmp(zero, carried, 16) == 0) {
            printf("FAIL segment 1 repeats segment 0, or carried out of j\n");
            failures++;
        }
        memset(zero, 0, 16);
        lfac_chunk_xor(&c, NONCE, 2, 3, 0, zero, 16);
        expect("SYNC edition 1 k=3", zero, k_sync, 16);

        /* One call across the segment boundary reloads the counter. */
        memset(span, 0, 32);
        lfac_chunk_xor(&c, NONCE, 0, 3, 1048560, span, 32);
        expect("across the boundary, before", span, k_last, 16);
        expect("across the boundary, after", span + 16, k_seg1, 16);
    }

    if (lfac_chunk_sequence(0, 0, 3) != 0x800000000003ull ||
        lfac_chunk_sequence(2, 0, 3) != 0x820000000003ull ||
        lfac_chunk_sequence(0, 1, 3) != 0x800100000003ull) {
        printf("FAIL chunk sequence layout\n");
        failures++;
    }
    printf(failures ? "test_crypt: %d failures\n" : "test_crypt: ok\n", failures);
    return failures != 0;
}
