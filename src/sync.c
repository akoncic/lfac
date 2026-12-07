/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include "le.h"
#include "reader_internal.h"

#define SYNC_HEAD_LEN 8u          /* edition_count u16, 6 reserved bytes */
#define SYNC_DESC_FIXED_LEN 36u   /* through content_hash (A.9) */
#define SYNC_CHUNK_DESC_LEN 16u

/*
 * Walk the SYNC edition descriptors (A.9). Fields are packed with no
 * alignment padding, so every load here is byte-wise. A descriptor's size
 * is 40 + edition_id_len + 16 x chapter_count, and both of those come from
 * the file: each is checked against the bytes remaining before it is used.
 * After edition_count descriptors the walk must have consumed the body
 * exactly.
 */
lfac_status lfac_sync_walk(const uint8_t *body, size_t body_len, lfac_sync_edition *out,
                           size_t *edition_count)
{
    size_t count, e, o;

    if (body_len < SYNC_HEAD_LEN) {
        return LFAC_ERR_SYNC_WALK;
    }
    count = lfac_load_le16(body);
    /* The 7-bit keystream domain 0x01 + e must not overflow (A.8, A.9). */
    if (count > LFAC_SYNC_MAX_EDITIONS) {
        return LFAC_ERR_SYNC_EDITIONS;
    }

    o = SYNC_HEAD_LEN;
    for (e = 0; e < count; e++) {
        lfac_sync_edition *d = &out[e];
        size_t remaining = body_len - o;
        uint64_t dir_len;

        if (remaining < SYNC_DESC_FIXED_LEN) {
            return LFAC_ERR_SYNC_WALK;
        }
        d->locator_scheme = body[o];
        d->anchor_granularity = body[o + 1];
        d->edition_id_len = lfac_load_le16(body + o + 2);
        d->content_hash_off = o + 4;
        d->edition_id_off = o + SYNC_DESC_FIXED_LEN;
        remaining -= SYNC_DESC_FIXED_LEN;

        /* edition_id, then the 4-byte chapter_count. */
        if (remaining < (size_t)d->edition_id_len + 4u) {
            return LFAC_ERR_SYNC_WALK;
        }
        o = d->edition_id_off + d->edition_id_len;
        d->chapter_count = lfac_load_le32(body + o);
        o += 4;
        remaining -= (size_t)d->edition_id_len + 4u;

        /* 16 x chapter_count is computed in 64 bits: chapter_count is a
         * u32 from the file and the product can exceed 32 bits. */
        dir_len = (uint64_t)d->chapter_count * SYNC_CHUNK_DESC_LEN;
        if (dir_len > remaining) {
            return LFAC_ERR_SYNC_WALK;
        }
        d->chunk_dir_off = o;
        o += (size_t)dir_len;
    }

    if (o != body_len) {
        return LFAC_ERR_SYNC_WALK;
    }
    *edition_count = count;
    return LFAC_OK;
}
