/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Varints (addendum A.1).
 */
#include <string.h>

#include "test_util.h"
#include "varint.h"

static void check_round_trip(uint32_t v, const uint8_t *expect, size_t expect_len)
{
    uint8_t buf[LFAC_VARINT_MAX_LEN];
    uint32_t got = 0;
    size_t used = 0;
    size_t n = lfac_varint_encode(v, buf);

    CHECK(n == expect_len);
    CHECK(memcmp(buf, expect, expect_len) == 0);
    CHECK(lfac_varint_decode(buf, n, &got, &used) == LFAC_OK);
    CHECK(got == v);
    CHECK(used == n);
}

static void check_reject(const uint8_t *p, size_t n, lfac_status expect)
{
    uint32_t got = 0xDEADBEEFu;
    size_t used = 99;

    CHECK(lfac_varint_decode(p, n, &got, &used) == expect);
    /* Outputs are untouched on error. */
    CHECK(got == 0xDEADBEEFu);
    CHECK(used == 99);
}

int main(void)
{
    /* The boundary values, with their exact encodings. */
    {
        static const uint8_t e0[] = {0x00};
        static const uint8_t e127[] = {0x7F};
        static const uint8_t e128[] = {0x80, 0x01};
        static const uint8_t e16383[] = {0xFF, 0x7F};
        static const uint8_t e16384[] = {0x80, 0x80, 0x01};
        static const uint8_t emax[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x0F};

        check_round_trip(0u, e0, sizeof e0);
        check_round_trip(127u, e127, sizeof e127);
        check_round_trip(128u, e128, sizeof e128);
        check_round_trip(16383u, e16383, sizeof e16383);
        check_round_trip(16384u, e16384, sizeof e16384);
        check_round_trip(0xFFFFFFFFu, emax, sizeof emax);
    }

    /* Every length boundary, both sides. The encoder must write shortest
     * form, so the length is determined by the value. */
    {
        static const uint32_t firsts[] = {0u, 0x80u, 0x4000u, 0x200000u, 0x10000000u};
        size_t len;
        for (len = 1; len <= 5; len++) {
            uint8_t buf[LFAC_VARINT_MAX_LEN];
            uint32_t got = 0;
            size_t used = 0;
            uint32_t lo = firsts[len - 1];
            uint32_t hi = len < 5 ? firsts[len] - 1u : 0xFFFFFFFFu;

            CHECK(lfac_varint_encode(lo, buf) == len);
            CHECK(lfac_varint_decode(buf, len, &got, &used) == LFAC_OK && got == lo);
            CHECK(lfac_varint_encode(hi, buf) == len);
            CHECK(lfac_varint_decode(buf, len, &got, &used) == LFAC_OK && got == hi);
        }
    }

    /* A.1, bound 1: at most 5 bytes. A 6-byte encoding is rejected. */
    {
        static const uint8_t six[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x00};
        static const uint8_t six_ones[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
        check_reject(six, sizeof six, LFAC_ERR_VARINT_TOO_LONG);
        check_reject(six_ones, sizeof six_ones, LFAC_ERR_VARINT_TOO_LONG);
    }

    /* A.1, bound 2: below 2^32. A 5-byte encoding of 2^32 and of the
     * largest 35-bit value are both rejected. */
    {
        static const uint8_t two_pow_32[] = {0x80, 0x80, 0x80, 0x80, 0x10};
        static const uint8_t all_bits[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x7F};
        static const uint8_t top_bits_set[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x1F};
        check_reject(two_pow_32, sizeof two_pow_32, LFAC_ERR_VARINT_RANGE);
        check_reject(all_bits, sizeof all_bits, LFAC_ERR_VARINT_RANGE);
        check_reject(top_bits_set, sizeof top_bits_set, LFAC_ERR_VARINT_RANGE);
    }

    /* A.1, bound 3: shortest form. The simplest case is 80 00. */
    {
        static const uint8_t pad2[] = {0x80, 0x00};
        static const uint8_t pad3[] = {0xFF, 0x80, 0x00};
        static const uint8_t pad5[] = {0x80, 0x80, 0x80, 0x80, 0x00};
        check_reject(pad2, sizeof pad2, LFAC_ERR_VARINT_PADDED);
        check_reject(pad3, sizeof pad3, LFAC_ERR_VARINT_PADDED);
        check_reject(pad5, sizeof pad5, LFAC_ERR_VARINT_PADDED);
    }

    /* The single byte 00 is the one zero-final encoding A.1 allows. */
    {
        static const uint8_t zero[] = {0x00};
        uint32_t got = 1;
        size_t used = 0;
        CHECK(lfac_varint_decode(zero, 1, &got, &used) == LFAC_OK);
        CHECK(got == 0 && used == 1);
    }

    /* Input that ends inside a value. A.1 requires every read to be
     * checked against the bytes remaining. */
    {
        static const uint8_t cut1[] = {0x80};
        static const uint8_t cut4[] = {0xFF, 0xFF, 0xFF, 0xFF};
        check_reject(cut1, 0, LFAC_ERR_TRUNCATED);
        check_reject(cut1, sizeof cut1, LFAC_ERR_TRUNCATED);
        check_reject(cut4, sizeof cut4, LFAC_ERR_TRUNCATED);
    }

    /* Decoding stops at the end of the value and reports its length, so a
     * stream of varints can be walked. */
    {
        static const uint8_t two[] = {0x80, 0x01, 0x7F};
        uint32_t got = 0;
        size_t used = 0;
        CHECK(lfac_varint_decode(two, sizeof two, &got, &used) == LFAC_OK);
        CHECK(got == 128u && used == 2);
        CHECK(lfac_varint_decode(two + used, sizeof two - used, &got, &used) == LFAC_OK);
        CHECK(got == 127u && used == 1);
    }

    return TEST_RESULT();
}
