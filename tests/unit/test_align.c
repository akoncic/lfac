/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "align.h"
#include "test_util.h"

int main(void)
{
    uint64_t out = 0;
    uint64_t n;

    CHECK(lfac_pad8(0) == 0);
    CHECK(lfac_pad8(1) == 7);
    CHECK(lfac_pad8(7) == 1);
    CHECK(lfac_pad8(8) == 0);
    CHECK(lfac_pad8(9) == 7);

    /* The 10 h / 2000 ms SEEK body: 216 020 bytes needs
     * 4 bytes of padding, for a framed extent of 216 040. */
    CHECK(lfac_pad8(216020u) == 4);
    CHECK(16u + 216020u + lfac_pad8(216020u) == 216040u);

    for (n = 0; n < 64; n++) {
        CHECK(lfac_align8(n, &out) == LFAC_OK);
        CHECK(lfac_is_aligned8(out));
        CHECK(out >= n && out - n < 8);
        CHECK(out - n == lfac_pad8(n));
    }

    CHECK(lfac_is_aligned8(0));
    CHECK(!lfac_is_aligned8(4));

    /* The last aligned value is fine. One past it cannot round up. */
    CHECK(lfac_align8(UINT64_MAX - 7u, &out) == LFAC_OK);
    CHECK(out == UINT64_MAX - 7u);
    out = 123;
    CHECK(lfac_align8(UINT64_MAX - 6u, &out) == LFAC_ERR_OVERFLOW);
    CHECK(lfac_align8(UINT64_MAX, &out) == LFAC_ERR_OVERFLOW);
    CHECK(out == 123); /* untouched on error */

    return TEST_RESULT();
}
