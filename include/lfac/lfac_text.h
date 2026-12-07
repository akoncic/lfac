/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * Transcript and sync: the span and anchor streams of A.8 and A.9, the
 * reader's access to them, and audio-to-text translation.
 *
 * Text-to-audio is not here. A.9 leaves locator ordering to the client,
 * so the library hands back a chapter's anchors exactly as written and the
 * client does the rest (A.17).
 */
#ifndef LFAC_LFAC_TEXT_H
#define LFAC_LFAC_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"
#include "lfac/lfac_read.h"

#ifdef __cplusplus
extern "C" {
#endif

/** ---- span streams (A.8) ------------------------------------------------ */

typedef struct lfac_word {
    uint32_t start_delta_ms; /**< since the span's start */
    uint32_t off;            /**< byte range [off, off + len) into the span's text */
    uint32_t len;
} lfac_word;

typedef struct lfac_text_span {
    uint32_t start_delta_ms; /**< since the previous span's start; the first, since the chapter's */
    uint64_t start_ms;       /**< since the chapter's start: the deltas summed. Set by decode, ignored by encode */
    uint32_t dur_ms;
    const uint8_t *text;     /**< UTF-8, not NUL-terminated */
    uint32_t text_len;
    const lfac_word *words;  /**< word granularity only */
    uint32_t word_count;
} lfac_text_span;

/** A decoded chunk. The spans point into memory this owns. */
typedef struct lfac_transcript {
    lfac_text_span *spans;
    size_t count;
    uint8_t *raw;
    lfac_word *words;
} lfac_transcript;

/**
 * Encode spans as a span stream. word_level selects granularity 0x02, in
 * which every span carries a word count. On LFAC_OK the caller frees *out.
 * Returns LFAC_ERR_REJECTED for a word that runs outside its span's text.
 */
lfac_status lfac_span_stream_encode(const lfac_text_span *spans, size_t count, int word_level,
                                    uint8_t **out, size_t *out_len);

/**
 * Decode a span stream. Every varint is checked against A.1's bounds,
 * every length against the bytes remaining, and every word against its
 * span's text. The stream must be consumed exactly. On any failure
 * nothing is returned: a chunk is skipped whole, never partly used
 * (A.15). raw is copied.
 */
lfac_status lfac_span_stream_decode(const uint8_t *raw, size_t raw_len, int word_level,
                                    lfac_transcript *out);
void lfac_transcript_free(lfac_transcript *t);

/** ---- anchor streams (A.9) ---------------------------------------------- */

#define LFAC_ANCHOR_AUDIO_ONLY 0x01u /**< opens a span with no text counterpart */
#define LFAC_ANCHOR_TEXT_ONLY 0x02u  /**< a locator with no audio counterpart */

typedef struct lfac_anchor {
    uint32_t audio_delta_ms; /**< since the previous anchor; the first, since the chapter's start */
    uint64_t audio_ms;       /**< since the chapter's start. Set by decode, ignored by encode */
    uint8_t aflags;          /**< as stored, reserved bits included */
    const uint8_t *locator;  /**< encoding per the edition's locator_scheme */
    uint32_t locator_len;
} lfac_anchor;

typedef struct lfac_anchor_list {
    lfac_anchor *anchors;
    size_t count;
    uint8_t *raw;
} lfac_anchor_list;

lfac_status lfac_anchor_stream_encode(const lfac_anchor *anchors, size_t count, uint8_t **out,
                                      size_t *out_len);
/**
 * Decode an anchor stream, with the same checks as a span stream, and
 * A.9's: no anchor has both flags, an AUDIO_ONLY anchor has no locator,
 * and a TEXT_ONLY anchor has an audio_delta of 0.
 */
lfac_status lfac_anchor_stream_decode(const uint8_t *raw, size_t raw_len,
                                      lfac_anchor_list *out);
void lfac_anchor_list_free(lfac_anchor_list *a);

/**
 * Audio to text (A.9). t_ms is measured from the chapter's start.
 *
 * The governing anchor is the last one at or before t_ms, skipping
 * TEXT_ONLY anchors. If it is AUDIO_ONLY, the answer is the nearest
 * earlier anchor that carries neither flag. Returns that anchor, or NULL
 * for "no position": nothing with a text position comes before t_ms in
 * this chapter's chunk. The previous chapter's chunk is never consulted,
 * and the client falls back to the chapter start.
 */
const lfac_anchor *lfac_anchors_audio_to_text(const lfac_anchor_list *a, uint64_t t_ms);

/** ---- chunks (A.8) ------------------------------------------------------ */

/**
 * Compress raw as one chunk: a single zstd frame with the content size in
 * its header, no dictionary, no checksum, and a window of at most 8 MiB.
 * On LFAC_OK the caller frees *out. Returns LFAC_ERR_REJECTED for more
 * than 256 MiB.
 *
 * The bytes depend on the zstd version and level, which is why golden
 * files are built from checked-in chunks and never recompressed.
 */
lfac_status lfac_chunk_compress(const uint8_t *raw, size_t raw_len, uint8_t **out,
                                size_t *out_len);

/**
 * Decompress one chunk under A.8's frame rules: exactly one frame, no
 * dictionary ID, a content size equal to raw_len, a window of at most
 * 8 MiB. Decompression is streamed and the output grows as it arrives, so
 * a descriptor cannot make the reader allocate raw_len bytes up front.
 * Returns LFAC_ERR_CHUNK_FRAME if any rule is broken. The caller frees
 * *out.
 */
lfac_status lfac_chunk_decompress(const uint8_t *comp, size_t comp_len, uint32_t raw_len,
                                  uint8_t **out);

/** ---- the reader's view ------------------------------------------------- */

/**
 * Read the TRSC directory and the SYNC descriptors, and the chapter table
 * if it is not loaded yet. A structure that fails its checks is skipped
 * and the rest stays usable (A.15: soft). What was skipped is in
 * lfac_reader_defects().
 */
lfac_status lfac_reader_load_text(lfac_reader *r);

#define LFAC_DEFECT_TRSC 0x8u  /**< the TRSC directory is invalid and was skipped (A.8) */
#define LFAC_DEFECT_SYNC 0x10u /**< the SYNC descriptors do not walk and were skipped (A.9) */

/** 0 if the file has no usable transcript, else 1 with its granularity. */
int lfac_reader_transcript(const lfac_reader *r, uint8_t *granularity);

typedef struct lfac_edition {
    uint8_t locator_scheme;
    uint8_t anchor_granularity;
    const uint8_t *edition_id; /**< UTF-8, not NUL-terminated */
    size_t edition_id_len;
    const uint8_t *content_hash; /**< 32 bytes: compared, never computed (A.9) */
    /** 0 when locator_scheme is one this version does not define. A reader
     * skips such an edition and keeps the others (A.15). */
    int known_scheme;
} lfac_edition;

size_t lfac_reader_edition_count(const lfac_reader *r);
lfac_status lfac_reader_edition(const lfac_reader *r, size_t e, lfac_edition *out);

/**
 * Chapter k's transcript. *present is 0, with LFAC_OK, when the chapter
 * has an all-zero descriptor: a chapter with no transcript, such as a
 * parent chapter whose own span is empty (A.7).
 *
 * Any failure means the chunk was skipped: LFAC_ERR_CHUNK_BOUNDS for a
 * descriptor that points outside CDAT, LFAC_ERR_CHUNK_FRAME, a varint
 * error, or LFAC_ERR_CHUNK_STREAM. LFAC_ERR_NO_KEY means the chunk is
 * encrypted and the key for its chapter was not given to the reader
 * (lfac_protect.h).
 */
lfac_status lfac_reader_transcript_chapter(lfac_reader *r, size_t k, int *present,
                                           lfac_transcript *out);

/** Chapter k's anchors in edition e, exactly as written. */
lfac_status lfac_reader_anchors(lfac_reader *r, size_t e, size_t k, int *present,
                                lfac_anchor_list *out);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_TEXT_H */
