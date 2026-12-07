/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * 8-byte alignment helpers (A.1).
 *
 * Every section starts on an 8-byte boundary, and CDAT chunks do too
 * (A.12). Offsets are uint64_t throughout so that files over 4 GiB do not
 * depend on the width of size_t.
 */
#ifndef LFAC_SRC_ALIGN_H
#define LFAC_SRC_ALIGN_H

#include <stdint.h>

#include "lfac/lfac.h"

#define LFAC_ALIGNMENT 8u /* A.1 */

/* Zero bytes needed after n to reach the next 8-byte boundary: 0 to 7. */
static inline uint64_t lfac_pad8(uint64_t n)
{
    return (LFAC_ALIGNMENT - (n & (LFAC_ALIGNMENT - 1u))) & (LFAC_ALIGNMENT - 1u);
}

static inline int lfac_is_aligned8(uint64_t n)
{
    return (n & (LFAC_ALIGNMENT - 1u)) == 0u;
}

/*
 * Round n up to an 8-byte boundary. Offsets come from untrusted files, so
 * the wrap near UINT64_MAX is reported and never silently taken.
 */
static inline lfac_status lfac_align8(uint64_t n, uint64_t *out)
{
    uint64_t pad = lfac_pad8(n);
    if (n > UINT64_MAX - pad) {
        return LFAC_ERR_OVERFLOW;
    }
    *out = n + pad;
    return LFAC_OK;
}

#endif /* LFAC_SRC_ALIGN_H */
