/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * liblfac: reference implementation of the LFAC container, format 1.0.
 * The normative source is docs/lfac-addendum-a.md. Section references in
 * comments (A.1, A.11, ...) point into that document.
 */
#ifndef LFAC_LFAC_H
#define LFAC_LFAC_H

#ifdef __cplusplus
extern "C" {
#endif

#define LFAC_FORMAT_VERSION_MAJOR 1 /**< A.3 */
#define LFAC_FORMAT_VERSION_MINOR 0 /**< A.3 */

/**
 * One status type for the whole library. The failures are kept apart
 * because the addendum states them as separate requirements and the tests
 * name each one.
 */
typedef enum lfac_status {
    LFAC_OK = 0,
    LFAC_ERR_TRUNCATED,       /**< input ended inside a value, or a read past the end */
    LFAC_ERR_OVERFLOW,        /**< a 64-bit offset or length would wrap */
    LFAC_ERR_VARINT_TOO_LONG, /**< more than 5 bytes (A.1) */
    LFAC_ERR_VARINT_RANGE,    /**< value at or above 2^32 (A.1) */
    LFAC_ERR_VARINT_PADDED,   /**< not in shortest form (A.1) */
    LFAC_ERR_IO,              /**< the byte source reported a failure */
    LFAC_ERR_NOMEM,
    LFAC_ERR_BAD_MAGIC,       /**< not an LFAC file (A.3) */
    LFAC_ERR_VERSION,         /**< unknown major version (A.3) */
    LFAC_ERR_HEADER_CRC,      /**< A.3 */
    LFAC_ERR_RESERVED_FLAG,   /**< header flag bit 2 set (A.2) */
    LFAC_ERR_HEADER_FIELD,    /**< a header field has a value 1.0 does not allow (A.3) */
    LFAC_ERR_UNSUPPORTED,     /**< a codec, channel count or section encoding 1.0 cannot read */
    LFAC_ERR_FRAMING,         /**< section framing runs outside the file or off the 8-byte grid (A.4) */
    LFAC_ERR_SECTION_ORDER,   /**< a required section is missing, repeated or out of order (A.2) */
    LFAC_ERR_FOOTER_VOID,     /**< the footer failed a structural or hash check; it must not be used (A.13) */
    LFAC_ERR_AUDI_TILE,       /**< AUDI records do not tile the body (A.10) */
    LFAC_ERR_AUDI_PLEN_ZERO,  /**< a record with plen 0 (A.10) */
    LFAC_ERR_SYNC_WALK,       /**< SYNC descriptors do not tile the body (A.9) */
    LFAC_ERR_SYNC_EDITIONS,   /**< edition_count above 127 (A.9) */
    LFAC_ERR_CBOR,            /**< META is not well-formed CBOR, or a map key repeats (A.5) */
    LFAC_ERR_META_TYPE,       /**< a recognized META key has the wrong type, or META holds a tag (A.5) */
    LFAC_ERR_REJECTED,        /**< the writer refuses: the file would not conform */
    LFAC_ERR_CHAP,            /**< CHAP records do not tile the body, or there are none (A.7) */
    LFAC_ERR_SEEK,            /**< SEEK is inconsistent with the header, or an entry points nowhere (A.11) */
    LFAC_ERR_RANGE,           /**< a time at or past the end of the program */
    LFAC_ERR_TRSC,            /**< the TRSC directory is invalid (A.8) */
    LFAC_ERR_CHUNK_BOUNDS,    /**< a chunk descriptor points outside CDAT, or is over 256 MiB (A.8, A.12) */
    LFAC_ERR_CHUNK_FRAME,     /**< a chunk is not one zstd frame under A.8's rules */
    LFAC_ERR_CHUNK_STREAM,    /**< a decompressed chunk is not a valid span or anchor stream (A.8, A.9) */
    LFAC_ERR_PROT,            /**< PROT is not what its fields say, or names an unknown scheme (A.6) */
    LFAC_ERR_NO_KEY,          /**< the key that protects this audio or chunk was not supplied */
    LFAC_END                  /**< not an error: an iterator has no more items */
} lfac_status;

/** A short fixed name for a status, for messages. Never NULL. */
const char *lfac_status_str(lfac_status s);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_H */
