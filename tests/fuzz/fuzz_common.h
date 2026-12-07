/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Shared by the fuzz targets.
 *
 * Most parsers in the reader are reached through a file that opens: a
 * header with a good CRC, and sections whose framing walks. A fuzzer
 * handed a whole file spends its time failing the CRC. So the targets
 * build a well-formed file around the bytes under test: the fuzz input
 * becomes one or more section bodies, and everything else is valid.
 *
 * Input format for the targets that take several bodies: each part but
 * the last is a u16 little-endian length followed by that many bytes. The
 * last part is whatever remains. A length that overruns the input is cut
 * to what is there.
 */
#ifndef LFAC_TESTS_FUZZ_COMMON_H
#define LFAC_TESTS_FUZZ_COMMON_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "hash.h"
#include "le.h"
#include "lfac/lfac_read.h"

/* The entry point libFuzzer calls. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct fz_part {
    const uint8_t *p;
    size_t n;
} fz_part;

/* Split the input into `count` parts. */
static inline void fz_split(const uint8_t *data, size_t size, fz_part *parts, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        size_t n = size;
        if (i + 1 < count) {
            if (size < 2) {
                n = 0;
                size = 0;
            } else {
                n = lfac_load_le16(data);
                data += 2;
                size -= 2;
                if (n > size) {
                    n = size;
                }
            }
        }
        parts[i].p = data;
        parts[i].n = n;
        data += n;
        size -= n;
    }
}

typedef struct fz_section {
    const char *tag;
    uint32_t sflags;
    const uint8_t *body;
    size_t n;
} fz_section;

typedef struct fz_file {
    uint8_t *p;
    size_t n;
} fz_file;

static inline void fz_put(fz_file *f, const void *p, size_t n)
{
    if (n > 0) {
        memcpy(f->p + f->n, p, n);
        f->n += n;
    }
}

/*
 * Lay out a file: header, the given sections with correct framing and
 * padding, then FOOT with the given body. The header's offsets and CRC
 * are right. Nothing about the bodies is checked. The caller frees f->p.
 * Returns 0 if memory ran out.
 */
static inline int fz_build(fz_file *f, const fz_section *secs, int count, const uint8_t *foot,
                           size_t foot_n, uint16_t flags, uint8_t channels, uint64_t duration_ms)
{
    static const uint8_t zeros[8] = {0};
    uint8_t framing[16];
    uint64_t seek_off = 0, payload_off = 0;
    size_t total = 64 + 16 + foot_n;
    int i;

    for (i = 0; i < count; i++) {
        total += 16 + secs[i].n + 8;
    }
    f->p = calloc(total, 1);
    f->n = 64;
    if (f->p == NULL) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (memcmp(secs[i].tag, "SEEK", 4) == 0) {
            seek_off = f->n;
        } else if (memcmp(secs[i].tag, "AUDI", 4) == 0) {
            payload_off = f->n;
        }
        memcpy(framing, secs[i].tag, 4);
        lfac_store_le32(framing + 4, secs[i].sflags);
        lfac_store_le64(framing + 8, secs[i].n);
        fz_put(f, framing, 16);
        fz_put(f, secs[i].body, secs[i].n);
        fz_put(f, zeros, (8 - secs[i].n % 8) % 8);
    }
    memcpy(f->p, "LFAC", 4);
    f->p[4] = 1;
    lfac_store_le16(f->p + 0x06, flags);
    f->p[8] = 0x01;
    f->p[9] = channels;
    lfac_store_le16(f->p + 0x0A, 960);
    lfac_store_le64(f->p + 0x0C, duration_ms);
    lfac_store_le64(f->p + 0x14, seek_off);
    lfac_store_le64(f->p + 0x1C, payload_off);
    lfac_store_le64(f->p + 0x24, f->n);
    lfac_store_le64(f->p + 0x2C, 64);
    lfac_store_le32(f->p + 0x3C, lfac_crc32(f->p, 0x3C));

    memcpy(framing, "FOOT", 4);
    lfac_store_le32(framing + 4, 0);
    lfac_store_le64(framing + 8, foot_n);
    fz_put(f, framing, 16);
    fz_put(f, foot, foot_n);
    return 1;
}

/* A valid minimal footer body: just the end record, with its hash. */
static inline size_t fz_end_record(uint8_t out[30], const fz_file *f_before_foot_body,
                                   uint64_t footer_off)
{
    uint8_t framing[16];
    lfac_xxh64_stream *h = lfac_xxh64_stream_new();
    uint64_t hash = 0;

    (void)f_before_foot_body;
    memcpy(framing, "FOOT", 4);
    lfac_store_le32(framing + 4, 0);
    lfac_store_le64(framing + 8, 30);
    if (h != NULL) {
        lfac_xxh64_stream_update(h, framing, 16);
        hash = lfac_xxh64_stream_digest(h);
        lfac_xxh64_stream_free(h);
    }
    out[0] = 0x00;
    out[1] = 0;
    lfac_store_le32(out + 2, 24);
    memcpy(out + 6, "LFACEND.", 8);
    lfac_store_le64(out + 14, footer_off);
    lfac_store_le64(out + 22, hash);
    return 30;
}

/* Small fixed bodies for the sections a target is not fuzzing. */
#define FZ_N_RECORDS 300 /* 6 s of one-byte records */
#define FZ_DURATION_MS 6000

static const uint8_t FZ_META[1] = {0xA0};                                  /* an empty map */
static const uint8_t FZ_PROT[24] = {0, 0, 0, 0, 1, 0, 0, 0};               /* one zeroed slot */
static const uint8_t FZ_CHAP2[4 + 2 * 17] = {                              /* chapters at 0 and 3000 */
    2, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 'a',
    0xB8, 0x0B, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 'b'};

/* AUDI: FZ_N_RECORDS records of one byte each, a 20 ms SILK header. */
static inline uint8_t *fz_audi(size_t *n)
{
    uint8_t *p = malloc(3 * FZ_N_RECORDS);
    int i;
    for (i = 0; p != NULL && i < FZ_N_RECORDS; i++) {
        p[3 * i] = 1;
        p[3 * i + 1] = 0;
        p[3 * i + 2] = 0x08;
    }
    *n = 3 * FZ_N_RECORDS;
    return p;
}

#endif /* LFAC_TESTS_FUZZ_COMMON_H */
