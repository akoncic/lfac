/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * The META block (A.5): one CBOR map of title-level metadata.
 */
#ifndef LFAC_LFAC_META_H
#define LFAC_LFAC_META_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LFAC_META_BODY_CAP 262144u  /**< A.5: 256 KiB, measured over the encoded body */
#define LFAC_COVER_THUMB_CAP 32768u /**< A.5 */

/** A run of bytes owned by someone else. */
typedef struct lfac_span {
    const uint8_t *p;
    size_t n;
} lfac_span;

typedef struct lfac_kv {
    lfac_span key;
    lfac_span value;
} lfac_kv;

/** One bit per recognized key, set in lfac_meta.present. Every key is
 * optional (A.5). */
#define LFAC_META_TITLE 0x0001u
#define LFAC_META_SUBTITLE 0x0002u
#define LFAC_META_AUTHORS 0x0004u
#define LFAC_META_NARRATORS 0x0008u
#define LFAC_META_PUBLISHER 0x0010u
#define LFAC_META_LANGUAGE 0x0020u
#define LFAC_META_IDS 0x0040u
#define LFAC_META_PUBDATE 0x0080u
#define LFAC_META_SERIES 0x0100u
#define LFAC_META_DESCRIPTION 0x0200u
#define LFAC_META_COVER_THUMB 0x0400u
#define LFAC_META_COVER_REF 0x0800u
#define LFAC_META_LOUDNESS 0x1000u
#define LFAC_META_SPEED_HINT 0x2000u

/**
 * META, decoded. Text is UTF-8 without a terminator. Spans point into
 * memory the caller keeps alive: the packaging input when writing, the
 * META body when reading.
 */
typedef struct lfac_meta {
    unsigned present;

    lfac_span title, subtitle, publisher, language, pubdate, description;
    lfac_span *authors;
    size_t n_authors;
    lfac_span *narrators;
    size_t n_narrators;
    lfac_kv *ids; /**< key and value are both text */
    size_t n_ids;

    lfac_span series_name;
    double series_index;

    lfac_span cover_thumb; /**< JPEG bytes */

    /** cover_ref describes the art in FOOT record 0x04. A writer derives
     * it from the art and ignores what is set here. */
    uint64_t cover_len;
    uint8_t cover_hash[8]; /**< xxHash64, canonical big-endian (A.1) */

    double i_lufs, lra, tp_dbfs; /**< loudness */
    double speed_min, speed_max; /**< speed_hint */

    /** Keys A.5 does not define. key is the key's text. value is its CBOR
     * encoding, carried verbatim (A.5: unknown keys are preserved). */
    lfac_kv *extra;
    size_t n_extra;
} lfac_meta;

/**
 * Encode META in LFAC deterministic CBOR: definite lengths, shortest
 * heads, keys sorted by encoded form, every float binary64. On LFAC_OK
 * *body is malloc'd and the caller frees it. A repeated key is
 * LFAC_ERR_CBOR.
 */
lfac_status lfac_meta_encode(const lfac_meta *m, uint8_t **body, size_t *body_len);

/**
 * Decode a META body. Returns LFAC_ERR_CBOR if the body is not exactly
 * one well-formed map with text keys, and LFAC_ERR_META_TYPE if a
 * recognized key has the wrong type or the map holds a tag. Spans point
 * into `body`, or into storage the decoder allocates when the body was
 * not in deterministic form. Release with lfac_meta_free.
 */
lfac_status lfac_meta_decode(const uint8_t *body, size_t body_len, lfac_meta *out,
                             void **storage);
void lfac_meta_free(lfac_meta *m, void *storage);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_META_H */
