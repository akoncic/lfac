/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <string.h>

#include "le.h"
#include "test_util.h"

int main(void)
{
    /* Distinct bytes, so a swapped or dropped byte changes the value. */
    static const uint8_t bytes[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    uint8_t out[8];

    CHECK(lfac_load_le16(bytes) == 0x2301u);
    CHECK(lfac_load_le32(bytes) == 0x67452301u);
    CHECK(lfac_load_le64(bytes) == 0xEFCDAB8967452301u);

    memset(out, 0, sizeof out);
    lfac_store_le16(out, 0x2301u);
    CHECK(memcmp(out, bytes, 2) == 0);

    memset(out, 0, sizeof out);
    lfac_store_le32(out, 0x67452301u);
    CHECK(memcmp(out, bytes, 4) == 0);

    memset(out, 0, sizeof out);
    lfac_store_le64(out, 0xEFCDAB8967452301u);
    CHECK(memcmp(out, bytes, 8) == 0);

    /* High bit set in every byte: catches sign extension in the shifts. */
    memset(out, 0xFF, sizeof out);
    CHECK(lfac_load_le16(out) == 0xFFFFu);
    CHECK(lfac_load_le32(out) == 0xFFFFFFFFu);
    CHECK(lfac_load_le64(out) == 0xFFFFFFFFFFFFFFFFu);

    /* Loads must work at an odd address. A.9's SYNC descriptors are packed
     * with no alignment padding. */
    {
        uint8_t buf[9];
        buf[0] = 0;
        memcpy(buf + 1, bytes, 8);
        CHECK(lfac_load_le64(buf + 1) == 0xEFCDAB8967452301u);
    }

    return TEST_RESULT();
}
