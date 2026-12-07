/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Smoke test for the vendored libraries: each one builds, links, reports
 * the pinned version, and does one known thing correctly. Golden files
 * depend on the exact libopus and zstd versions, so a
 * silent version change must fail here.
 */
#include <string.h>

#include <opus.h>
#include <zstd.h>

#include "aes.h"
#include "test_util.h"

int main(void)
{
    /* libopus: pinned version, and the float build. A
     * fixed-point build appends "-fixed" to the version string. */
    CHECK(strcmp(opus_get_version_string(), "libopus 1.6.1") == 0);

    /* zstd: pinned version. */
    CHECK(strcmp(ZSTD_versionString(), "1.5.7") == 0);
    CHECK(ZSTD_versionNumber() == 10507u);

    /* zstd: a frame starts with the bytes 28 B5 2F FD, the magic number in
     * little-endian order. A.15's CHUNK-ENC-CONJUNCTION relies on this. */
    {
        static const char text[] = "the quick brown fox jumps over the lazy dog";
        unsigned char comp[128];
        char back[sizeof text];
        size_t clen = ZSTD_compress(comp, sizeof comp, text, sizeof text, 19);
        size_t dlen;

        CHECK(!ZSTD_isError(clen));
        CHECK(clen >= 4 && comp[0] == 0x28 && comp[1] == 0xB5 && comp[2] == 0x2F &&
              comp[3] == 0xFD);
        CHECK(ZSTD_getFrameContentSize(comp, clen) == sizeof text);
        dlen = ZSTD_decompress(back, sizeof back, comp, clen);
        CHECK(dlen == sizeof text && memcmp(back, text, sizeof text) == 0);
    }

    /* tiny-AES-c: AES-128 on one block, FIPS-197 Appendix C.1. */
    {
        static const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                        0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
        static const uint8_t plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                          0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
        static const uint8_t cipher[16] = {0x69, 0xC4, 0xE0, 0xD8, 0x6A, 0x7B, 0x04, 0x30,
                                           0xD8, 0xCD, 0xB7, 0x80, 0x70, 0xB4, 0xC5, 0x5A};
        struct AES_ctx ctx;
        uint8_t block[16];

        CHECK(AES_KEYLEN == 16);
        memcpy(block, plain, sizeof block);
        AES_init_ctx(&ctx, key);
        AES_ECB_encrypt(&ctx, block);
        CHECK(memcmp(block, cipher, sizeof block) == 0);
    }

    /* tiny-AES-c: the first counter block of A.6's audio vector, encrypted
     * as a single ECB block. The keystream XOR the plaintext 00..0F must
     * give the first 16 ciphertext bytes A.6 lists. This is the mechanism
     * protection builds on, checked here against the addendum and not against
     * itself. */
    {
        static const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                        0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
        static const uint8_t counter[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                            0x00, 0x00, 0x00, 0x09, 0x0C, 0xC8, 0x00, 0x00};
        static const uint8_t expect[16] = {0x98, 0xB2, 0x1F, 0x94, 0xDF, 0xEE, 0x8A, 0xDB,
                                           0x06, 0xD7, 0xCD, 0xB5, 0x3D, 0x16, 0x1A, 0x3E};
        struct AES_ctx ctx;
        uint8_t block[16];
        int i;

        memcpy(block, counter, sizeof block);
        AES_init_ctx(&ctx, key);
        AES_ECB_encrypt(&ctx, block);
        for (i = 0; i < 16; i++) {
            block[i] = (uint8_t)(block[i] ^ (uint8_t)i);
        }
        CHECK(memcmp(block, expect, sizeof block) == 0);
    }

    return TEST_RESULT();
}
