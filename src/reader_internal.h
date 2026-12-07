/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Shared between the reader's source files. Not installed.
 */
#ifndef LFAC_SRC_READER_INTERNAL_H
#define LFAC_SRC_READER_INTERNAL_H

#include "lfac/lfac_protect.h"
#include "lfac/lfac_read.h"

/* FOOT record 0x01 counts sections in a u16 (A.13), so a conforming file
 * cannot hold more than this many before FOOT. It also bounds the walk
 * over a file of garbage framings. */
#define LFAC_MAX_SECTIONS 65535u

#define LFAC_CORE_BOUND 2097152u       /* A.2: payload_off at most 2 MiB */
#define LFAC_CHUNK_LEN_CAP 268435456u  /* A.8: comp_len and raw_len at most 256 MiB */
#define LFAC_CHUNK_WINDOW_CAP 8388608u /* A.8: zstd window at most 8 MiB */
#define LFAC_CHUNK_DESC_LEN 16u
#define LFAC_FOOT_END_RECORD_LEN 30u   /* A.13: 6-byte record header, rlen 24 */
#define LFAC_FOOT_END_RLEN 24u
#define LFAC_FOOT_RECORD_HEADER_LEN 6u /* rtag u8, reserved u8, rlen u32 */

struct lfac_reader {
    lfac_source src;
    lfac_header header;
    lfac_section *sections;
    size_t section_count;
    unsigned defects;

    int footer_loaded;
    lfac_footer_record *records;
    size_t record_count;
    int has_total_samples;
    uint64_t total_samples;

    uint8_t *chap_body; /* owns the titles the chapter records point into */
    lfac_chapter_rec *chapters;
    size_t chapter_count;

    int text_loaded;
    uint8_t *trsc_body;          /* NULL when there is no usable transcript */
    uint8_t *sync_body;          /* owns what the edition records point into */
    lfac_sync_edition *editions; /* the in-memory index A.9 asks for */
    size_t edition_count;

    uint8_t *prot_body; /* owns the key IDs prot points into; NULL until loaded */
    lfac_protection prot;
    void *ciphers;      /* one lfac_cipher per key slot */
    uint8_t *held;      /* which slots have a key */

    int seek_head_loaded; /* SEEK's 8-byte head, read once */
    uint32_t quantum_ms;
    uint32_t entry_count;
};

/* header.c */
lfac_status lfac_header_parse(const uint8_t bytes[LFAC_HEADER_LEN], lfac_header *out);

/* section.c */
lfac_status lfac_section_walk(lfac_reader *r);

/* audi.c: a forward-only cursor over AUDI's records. It reads the 2-byte
 * length prefixes through a sliding window and never a payload. */
typedef struct lfac_audi_cursor {
    const lfac_source *src;
    uint64_t body_off, body_len;
    uint8_t *win;
    uint64_t win_off;
    size_t win_len;
    uint64_t index; /* the record the cursor is on */
    uint64_t off;   /* its offset from the first byte of AUDI's body */
} lfac_audi_cursor;

lfac_status lfac_audi_cursor_open(lfac_audi_cursor *c, const lfac_source *src,
                                  uint64_t body_off, uint64_t body_len);
/* Move forward to record `index`, which must not be behind the cursor. On
 * LFAC_OK *off is that record's offset from the first byte of the body. */
lfac_status lfac_audi_cursor_to(lfac_audi_cursor *c, uint64_t index, uint64_t *off);
void lfac_audi_cursor_close(lfac_audi_cursor *c);

#define LFAC_NOMINAL_PRE_ROLL 4u /* A.11: exactly 4 packets for codec_id 0x01 */
#define LFAC_PACKET_MS 20u       /* A.10 */
#define LFAC_SEEK_HEAD_LEN 8u
#define LFAC_SEEK_ENTRY_LEN 12u
#define LFAC_CHAP_RECORD_FIXED_LEN 16u

#endif /* LFAC_SRC_READER_INTERNAL_H */
