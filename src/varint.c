/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "varint.h"

size_t lfac_varint_encode(uint32_t v, uint8_t *out)
{
    size_t n = 0;
    /* Emit 7 bits at a time, low group first. Stopping as soon as the
     * remainder is zero is what makes the result shortest form (A.1). */
    while (v >= 0x80u) {
        out[n++] = (uint8_t)((v & 0x7Fu) | 0x80u);
        v >>= 7;
    }
    out[n++] = (uint8_t)v;
    return n;
}

lfac_status lfac_varint_decode(const uint8_t *p, size_t avail, uint32_t *value,
                               size_t *used)
{
    uint32_t v = 0;
    size_t i;

    for (i = 0; i < LFAC_VARINT_MAX_LEN; i++) {
        uint8_t b;

        if (i >= avail) {
            return LFAC_ERR_TRUNCATED;
        }
        b = p[i];

        /* The fifth byte carries value bits 28 to 31, so only its low four
         * bits may be set. A continuation bit here means a sixth byte
         * follows. Bits 4 to 6 would put the value at or above 2^32. */
        if (i == LFAC_VARINT_MAX_LEN - 1 && (b & 0xF0u) != 0u) {
            return (b & 0x80u) != 0u ? LFAC_ERR_VARINT_TOO_LONG
                                     : LFAC_ERR_VARINT_RANGE;
        }

        v |= (uint32_t)(b & 0x7Fu) << (7u * (unsigned)i);

        if ((b & 0x80u) == 0u) {
            /* A.1: the final byte is not 0x00 unless it is the only byte.
             * A zero final byte adds nothing, so the encoding is padded. */
            if (b == 0u && i > 0) {
                return LFAC_ERR_VARINT_PADDED;
            }
            *value = v;
            *used = i + 1;
            return LFAC_OK;
        }
    }

    /* Not reachable: the fifth byte either returned an error above or had
     * its continuation bit clear and returned from the loop. */
    return LFAC_ERR_VARINT_TOO_LONG;
}
