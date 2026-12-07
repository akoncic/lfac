/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * XXH64 (addendum A.1). These exact values
 * pin the algorithm and seed 0.
 */
#include "hash.h"
#include "test_util.h"

int main(void)
{
    static const char check[] = "123456789";

    CHECK(lfac_xxh64((const uint8_t *)check, 0) == 0xEF46DB3751D8E999u);
    CHECK(lfac_xxh64((const uint8_t *)check, 9) == 0x8CB841DB40E6AE83u);

    /* A.1 gives the seed-1 value so that a wrong seed is recognizable. */
    CHECK(lfac_xxh64((const uint8_t *)check, 9) != 0x1A4CC2C9E8079790u);

    return TEST_RESULT();
}
