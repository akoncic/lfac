/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * The writer.
 *
 * A writer computes layout, offsets, derived fields and checksums, and
 * nothing else (docs/packaging-input.md). Everything it does not derive is
 * handed to it. It trusts packet payloads and chunk contents.
 *
 * Every size is known before the first byte goes out, so the layout is
 * computed first and the file is then written front to back with no
 * seeking and no backpatching.
 */
#ifndef LFAC_LFAC_WRITE_H
#define LFAC_LFAC_WRITE_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"
#include "lfac/lfac_meta.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Where the file goes. write() appends len bytes and returns 0, or
 * non-zero on failure. It is called in file order. */
typedef struct lfac_sink {
    int (*write)(void *ctx, const void *data, size_t len);
    void *ctx;
} lfac_sink;

/** One chapter, as given to the writer. seek_entry is derived (A.7). */
typedef struct lfac_chapter {
    uint64_t start_ms; /**< media time (A.10) */
    uint8_t depth;
    lfac_span title;   /**< UTF-8, at most 65 535 bytes */
} lfac_chapter;

typedef struct lfac_pause {
    uint32_t start_ms;
    uint32_t dur_ms;
} lfac_pause;

/** One compressed chunk, as it will sit in CDAT: a single zstd frame under
 * A.8's rules. The writer copies it and never looks inside. A chapter with
 * no chunk has present 0 and gets an all-zero descriptor. */
typedef struct lfac_chunk {
    int present;
    lfac_span data;
    uint32_t raw_len;
} lfac_chunk;

/** One SYNC edition (A.9). chunks has one entry per chapter. */
typedef struct lfac_edition_input {
    uint8_t locator_scheme;
    uint8_t anchor_granularity;
    lfac_span edition_id; /**< UTF-8, at most 65 535 bytes */
    uint8_t content_hash[32];
    const lfac_chunk *chunks;
} lfac_edition_input;

/**
 * What a canonical, unprotected file is built from.
 *
 * The writer derives CHAP and the whole SEEK body from the chapters, the
 * quantum and the record lengths in AUDI (A.7, A.11). It reads each plen
 * and never a payload. It lays the chunks out in CDAT in A.12's order and
 * derives every chunk descriptor from where they land.
 */
typedef struct lfac_write_input {
    uint8_t channels;
    uint16_t pre_skip;
    uint64_t duration_ms;

    const lfac_meta *meta; /**< cover_ref in it is ignored: it is derived from `cover` */
    int has_cover;
    lfac_span cover;       /**< full-resolution JPEG, becomes FOOT record 0x04 */

    /** PROT is always present and sized for the key granularity, with its
     * key fields zeroed (A.6). */
    int per_chapter_keys;
    uint16_t key_count;

    const lfac_chapter *chapters; /**< at least one, in file order */
    size_t n_chapters;
    uint32_t quantum_ms;          /**< given, not chosen: at least 20, a multiple of 20 */
    lfac_span audi_body;          /**< records: u16 plen, then plen payload bytes (A.10) */

    /** TRSC and its chunks (A.8). transcript_chunks has one entry per
     * chapter. */
    int has_transcript;
    uint8_t transcript_granularity; /**< 1 or 2 */
    const lfac_chunk *transcript_chunks;
    /** SYNC and its chunks (A.9). No editions means no SYNC section. */
    const lfac_edition_input *editions;
    size_t n_editions; /**< at most 127 */
    /** The chunk-encryption election, written as sflags bit 1 at packaging
     * time (A.8). It takes effect only when the file is protected. */
    int elect_trsc;
    int elect_sync;

    int has_total_samples; /**< FOOT record 0x05 */
    uint64_t total_samples;
    int has_waveform;      /**< FOOT record 0x03 */
    uint16_t waveform_interval;
    lfac_span waveform_peaks;
    int has_pause_map;     /**< FOOT record 0x06 */
    uint16_t min_pause_ms;
    const lfac_pause *pauses;
    uint32_t n_pauses;
} lfac_write_input;

/**
 * Write the canonical file. Returns LFAC_ERR_REJECTED, having written
 * nothing, if the file would not conform: an encoded META over 256 KiB, a
 * thumbnail over 32 KiB, a navigation core over 2 MiB, AUDI records that
 * do not tile, more than 127 editions, or a chunk that is empty or over
 * 256 MiB. Raising quantum_ms to fit the core is the caller's
 * job, done before it calls this.
 *
 * The other things a writer must refuse (docs/packaging-input.md) are
 * checked where the packaging input is loaded.
 */
lfac_status lfac_write_canonical(const lfac_write_input *in, const lfac_sink *sink);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_WRITE_H */
