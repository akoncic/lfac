/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * CRC-32 (addendum A.1). The exact check
 * value is what pins the variant: three CRC-32 variants share the
 * polynomial and differ on reflection and final XOR.
 */
#include <string.h>

#include "hash.h"
#include "test_util.h"

int main(void)
{
    static const char check[] = "123456789";
    uint8_t header[60];
    size_t i;

    CHECK(lfac_crc32((const uint8_t *)check, 9) == 0xCBF43926u);

    /* The two variants A.1 names as wrong give these values over the same
     * input. Asserting inequality documents which mistakes this catches. */
    CHECK(lfac_crc32((const uint8_t *)check, 9) != 0xFC891918u); /* BZIP2 */
    CHECK(lfac_crc32((const uint8_t *)check, 9) != 0x0376E6E7u); /* MPEG-2 */

    CHECK(lfac_crc32((const uint8_t *)check, 0) == 0x00000000u);

    /* The real input is 60 header bytes (A.3). A single flipped bit must
     * change the result. */
    for (i = 0; i < sizeof header; i++) {
        header[i] = (uint8_t)i;
    }
    {
        uint32_t before = lfac_crc32(header, sizeof header);
        header[59] ^= 0x01u;
        CHECK(lfac_crc32(header, sizeof header) != before);
    }

    return TEST_RESULT();
}
