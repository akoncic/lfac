/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * The streaming reader.
 *
 * The reader never assumes the file is in memory. It asks its caller for
 * byte ranges through a callback, which is what lets a client open a title
 * from a few small ranged reads (paper 4.1, A.14). Opening a file reads the
 * 64-byte header and the 16-byte framing of each section. It never reads a
 * section body. The footer is read only when asked for.
 */
#ifndef LFAC_LFAC_READ_H
#define LFAC_LFAC_READ_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A byte source. read() must fill dst with len bytes starting at off and
 * return 0, or return non-zero on any failure. The reader checks every
 * range against size before asking, so read() is never called for bytes
 * outside the file.
 */
typedef struct lfac_source {
    int (*read)(void *ctx, uint64_t off, void *dst, size_t len);
    void *ctx;
    uint64_t size;
} lfac_source;

/** Read len bytes at off, after checking the range lies inside the source. */
lfac_status lfac_source_read(const lfac_source *src, uint64_t off, void *dst, size_t len);

/** A source over bytes already in memory. The bytes must outlive it. */
lfac_source lfac_memory_source(const uint8_t *data, size_t len);

/** The fixed header (A.3), decoded. */
typedef struct lfac_header {
    uint8_t version_major;
    uint8_t version_minor;
    uint16_t flags;
    uint8_t codec_id;
    uint8_t channels;
    uint16_t pre_skip;
    uint64_t duration_ms;
    uint64_t seek_index_off;
    uint64_t payload_off;
    uint64_t footer_off;
    uint64_t first_section_off;
    uint8_t enc_nonce[8];
    uint32_t crc32;
} lfac_header;

#define LFAC_HEADER_LEN 64u       /**< A.3 */
#define LFAC_FRAMING_LEN 16u      /**< A.4 */

#define LFAC_FLAG_ENCRYPTED 0x0001u  /**< A.3 bit 0 */
#define LFAC_FLAG_TRSC 0x0002u       /**< A.3 bit 1 */
#define LFAC_FLAG_RESERVED2 0x0004u  /**< A.3 bit 2, multi-stream, must be 0 */
#define LFAC_FLAG_SYNC 0x0008u       /**< A.3 bit 3 */

#define LFAC_SFLAG_COMPRESSED 0x1u        /**< A.4 bit 0, reserved in 1.0 */
#define LFAC_SFLAG_CHUNKS_ENCRYPTED 0x2u  /**< A.4 bit 1 */

/** Sections in A.2's order. The values are used to check that order. */
typedef enum lfac_section_kind {
    LFAC_SECT_META = 0,
    LFAC_SECT_PROT,
    LFAC_SECT_CHAP,
    LFAC_SECT_TRSC,
    LFAC_SECT_SYNC,
    LFAC_SECT_SEEK,
    LFAC_SECT_AUDI,
    LFAC_SECT_CDAT,
    LFAC_SECT_FOOT,
    LFAC_SECT_UNKNOWN /**< an unrecognized tag, skipped by length (A.2) */
} lfac_section_kind;

/** Maps a 4-byte tag to its kind. */
lfac_section_kind lfac_section_kind_of(const uint8_t tag[4]);

typedef struct lfac_section {
    uint8_t tag[4];
    lfac_section_kind kind;
    uint32_t sflags;
    uint64_t offset;     /**< of the 16-byte framing (A.4) */
    uint64_t body_off;
    uint64_t body_len;   /**< excludes framing and padding */
    uint64_t framed_len; /**< framing, body and padding, as FOOT record 0x01 counts it */
    int unreadable;      /**< sflags bit 0 is set: a 1.0 reader cannot read the body (A.4) */
} lfac_section;

/**
 * Defects a reader reports and survives (A.15: soft for a reader). The
 * file is still usable.
 */
#define LFAC_DEFECT_FLAGS_SECTIONS 0x1u /**< header flags disagree with the sections present; the walk wins (A.2) */
#define LFAC_DEFECT_CORE_BOUND 0x2u     /**< payload_off above 2 MiB (A.2) */
#define LFAC_DEFECT_FOOTER_TABLE 0x4u   /**< FOOT record 0x01 or 0x02 disagrees with the walk (A.13) */

typedef struct lfac_reader lfac_reader;

/**
 * Open a file: parse and check the header, then walk the section framing.
 * On LFAC_OK *out is a reader the caller closes. On any error *out is NULL
 * and the file must be treated as rejected.
 */
lfac_status lfac_reader_open(const lfac_source *src, lfac_reader **out);
void lfac_reader_close(lfac_reader *r);

const lfac_header *lfac_reader_header(const lfac_reader *r);
size_t lfac_reader_section_count(const lfac_reader *r);
const lfac_section *lfac_reader_section(const lfac_reader *r, size_t i);
/** The section of a known kind, or NULL if the file has none. */
const lfac_section *lfac_reader_find(const lfac_reader *r, lfac_section_kind kind);
unsigned lfac_reader_defects(const lfac_reader *r);

/** One footer TLV record (A.13). body_off is absolute. */
typedef struct lfac_footer_record {
    uint8_t rtag;
    uint32_t rlen;
    uint64_t body_off;
} lfac_footer_record;

/**
 * Read and check the footer. Returns LFAC_ERR_FOOTER_VOID if the records
 * do not tile, the end record is malformed, a known rtag repeats, or the
 * footer hash does not verify. A void footer exposes no records at all: a
 * reader must not act on records parsed before the fault (A.13). The file
 * itself stays usable.
 */
lfac_status lfac_reader_load_footer(lfac_reader *r);
size_t lfac_reader_footer_record_count(const lfac_reader *r);
const lfac_footer_record *lfac_reader_footer_record(const lfac_reader *r, size_t i);
/** FOOT record 0x05. Returns 1 and sets *out if the footer holds a usable one. */
int lfac_reader_total_samples(const lfac_reader *r, uint64_t *out);

/** One CHAP record (A.7). title points into memory the reader owns. */
typedef struct lfac_chapter_rec {
    uint64_t start_ms;   /**< exact, in media time (A.10) */
    uint32_t seek_entry; /**< the SEEK entry covering start_ms */
    uint8_t depth;       /**< 0 is top level */
    const uint8_t *title;
    size_t title_len;
} lfac_chapter_rec;

/**
 * Read the chapter table. Returns LFAC_ERR_CHAP if the records do not
 * tile the body or the table is empty. This checks structure only: order,
 * nesting and seek_entry values are lfacconform's to judge.
 */
lfac_status lfac_reader_load_chapters(lfac_reader *r);
size_t lfac_reader_chapter_count(const lfac_reader *r);
const lfac_chapter_rec *lfac_reader_chapter(const lfac_reader *r, size_t i);

/** Where to start reading and decoding to play from a time (A.11). */
typedef struct lfac_seek_point {
    uint64_t record_off;      /**< absolute file offset of the decode-start record */
    uint64_t decode_start_ms; /**< that record's timestamp */
    uint64_t sequence;        /**< its packet sequence number, for the A.6 counter block */
    uint8_t pre_roll;         /**< as stored in the entry */
    uint32_t entry;           /**< the SEEK entry used */
    uint32_t quantum_ms;
} lfac_seek_point;

/**
 * Look up the seek entry for time t_ms: entries[floor(t / quantum_ms)].
 * This reads SEEK's 8-byte head once, then exactly 12 bytes per lookup,
 * so a client over a network can seek without fetching the index.
 *
 * The caller reads from record_off, decodes forward, and discards
 * (t_ms - decode_start_ms) x 48 samples per channel. There is no pre_skip
 * term (A.10). Returns LFAC_ERR_RANGE if t_ms is not below duration_ms,
 * and LFAC_ERR_SEEK if the index is inconsistent or the entry points
 * outside AUDI.
 */
lfac_status lfac_reader_seek(lfac_reader *r, uint64_t t_ms, lfac_seek_point *out);

/**
 * Read AUDI records in order, starting at the record at an absolute file
 * offset: the first byte of AUDI's body, or a lfac_seek_point's
 * record_off. Payloads are handed back as stored, so in a protected file
 * they are ciphertext. Only the stretch being read is held in memory.
 */
typedef struct lfac_packet_iter lfac_packet_iter;

lfac_status lfac_packet_iter_open(const lfac_reader *r, uint64_t record_off,
                                  lfac_packet_iter **out);
/**
 * The next record. On LFAC_OK *payload points at plen bytes that stay
 * valid until the next call. LFAC_END when the body is used up.
 * LFAC_ERR_AUDI_TILE or LFAC_ERR_AUDI_PLEN_ZERO if the records stop
 * tiling.
 */
lfac_status lfac_packet_iter_next(lfac_packet_iter *it, const uint8_t **payload,
                                  uint16_t *plen);
void lfac_packet_iter_close(lfac_packet_iter *it);

/**
 * Find the footer from the end of the file, without the header: look for
 * the LFACEND. trailer at EOF-24 and read the offset beside it (A.13).
 * This is the recovery path for a file whose head is damaged.
 */
lfac_status lfac_footer_locate_from_end(const lfac_source *src, uint64_t *footer_off);

/**
 * Walk the AUDI records (A.10). They must tile the body exactly. On
 * LFAC_OK *record_count is N. The body is read in bounded pieces.
 */
lfac_status lfac_audi_walk(const lfac_source *src, const lfac_section *audi,
                           uint64_t *record_count);

/** One SYNC edition descriptor, located inside the SYNC body (A.9). */
typedef struct lfac_sync_edition {
    uint8_t locator_scheme;
    uint8_t anchor_granularity;
    uint16_t edition_id_len;
    size_t content_hash_off; /**< offsets are into the SYNC body */
    size_t edition_id_off;
    uint32_t chapter_count;
    size_t chunk_dir_off;
} lfac_sync_edition;

#define LFAC_SYNC_MAX_EDITIONS 127u /**< A.9 */

/**
 * Walk the SYNC edition descriptors in a body held in memory. Every
 * computed size is checked against the bytes remaining, and the walk must
 * consume the body exactly after edition_count descriptors. out has room
 * for LFAC_SYNC_MAX_EDITIONS entries.
 */
lfac_status lfac_sync_walk(const uint8_t *body, size_t body_len, lfac_sync_edition *out,
                           size_t *edition_count);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_READ_H */
