/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <string.h>

#include "hash.h"
#include "le.h"
#include "reader_internal.h"

const char *lfac_status_str(lfac_status s)
{
    switch (s) {
    case LFAC_OK: return "ok";
    case LFAC_ERR_TRUNCATED: return "truncated";
    case LFAC_ERR_OVERFLOW: return "offset overflow";
    case LFAC_ERR_VARINT_TOO_LONG: return "varint too long";
    case LFAC_ERR_VARINT_RANGE: return "varint out of range";
    case LFAC_ERR_VARINT_PADDED: return "varint not in shortest form";
    case LFAC_ERR_IO: return "read failed";
    case LFAC_ERR_NOMEM: return "out of memory";
    case LFAC_ERR_BAD_MAGIC: return "not an LFAC file";
    case LFAC_ERR_VERSION: return "unknown major version";
    case LFAC_ERR_HEADER_CRC: return "header CRC mismatch";
    case LFAC_ERR_RESERVED_FLAG: return "reserved header flag bit 2 is set";
    case LFAC_ERR_HEADER_FIELD: return "invalid header field";
    case LFAC_ERR_UNSUPPORTED: return "unsupported";
    case LFAC_ERR_FRAMING: return "section framing out of bounds";
    case LFAC_ERR_SECTION_ORDER: return "section missing, repeated or out of order";
    case LFAC_ERR_FOOTER_VOID: return "footer is void";
    case LFAC_ERR_AUDI_TILE: return "AUDI records do not tile";
    case LFAC_ERR_AUDI_PLEN_ZERO: return "AUDI record with plen 0";
    case LFAC_ERR_SYNC_WALK: return "SYNC descriptors do not tile";
    case LFAC_ERR_SYNC_EDITIONS: return "too many SYNC editions";
    case LFAC_ERR_CBOR: return "META is not well-formed CBOR";
    case LFAC_ERR_META_TYPE: return "META key has the wrong type";
    case LFAC_ERR_REJECTED: return "input rejected";
    case LFAC_ERR_CHAP: return "CHAP records do not tile";
    case LFAC_ERR_SEEK: return "SEEK index is inconsistent";
    case LFAC_ERR_RANGE: return "time is outside the program";
    case LFAC_ERR_TRSC: return "TRSC directory is invalid";
    case LFAC_ERR_CHUNK_BOUNDS: return "chunk descriptor points outside CDAT";
    case LFAC_ERR_CHUNK_FRAME: return "chunk is not one zstd frame under A.8's rules";
    case LFAC_ERR_CHUNK_STREAM: return "chunk is not a valid span or anchor stream";
    case LFAC_ERR_PROT: return "PROT is invalid";
    case LFAC_ERR_NO_KEY: return "key not supplied";
    case LFAC_END: return "end";
    }
    return "unknown status";
}

lfac_status lfac_source_read(const lfac_source *src, uint64_t off, void *dst, size_t len)
{
    /* Written so that off + len cannot wrap. */
    if (off > src->size || (uint64_t)len > src->size - off) {
        return LFAC_ERR_TRUNCATED;
    }
    if (len == 0) {
        return LFAC_OK;
    }
    return src->read(src->ctx, off, dst, len) == 0 ? LFAC_OK : LFAC_ERR_IO;
}

/*
 * Decode and check the fixed header (A.3). The checks are in the order a
 * reader can trust the bytes: magic, then major version, then CRC, and
 * only then the fields the CRC covers.
 */
lfac_status lfac_header_parse(const uint8_t b[LFAC_HEADER_LEN], lfac_header *h)
{
    static const uint8_t magic[4] = {0x4C, 0x46, 0x41, 0x43}; /* "LFAC" */

    if (memcmp(b, magic, 4) != 0) {
        return LFAC_ERR_BAD_MAGIC;
    }
    h->version_major = b[0x04];
    h->version_minor = b[0x05];
    /* Readers reject unknown majors. Minors are backward-compatible. */
    if (h->version_major != LFAC_FORMAT_VERSION_MAJOR) {
        return LFAC_ERR_VERSION;
    }
    h->crc32 = lfac_load_le32(b + 0x3C);
    if (lfac_crc32(b, 0x3C) != h->crc32) {
        return LFAC_ERR_HEADER_CRC;
    }

    h->flags = lfac_load_le16(b + 0x06);
    h->codec_id = b[0x08];
    h->channels = b[0x09];
    h->pre_skip = lfac_load_le16(b + 0x0A);
    h->duration_ms = lfac_load_le64(b + 0x0C);
    h->seek_index_off = lfac_load_le64(b + 0x14);
    h->payload_off = lfac_load_le64(b + 0x1C);
    h->footer_off = lfac_load_le64(b + 0x24);
    h->first_section_off = lfac_load_le64(b + 0x2C);
    memcpy(h->enc_nonce, b + 0x34, 8);

    /* Bit 2 is reserved for a multi-stream layout that 1.0 does not
     * define. A file with it set does not conform (A.2). */
    if ((h->flags & LFAC_FLAG_RESERVED2) != 0) {
        return LFAC_ERR_RESERVED_FLAG;
    }
    if (h->codec_id != 0x01 || (h->channels != 1 && h->channels != 2)) {
        return LFAC_ERR_UNSUPPORTED;
    }
    /* pre_skip is a whole number of 20 ms records (A.3, A.10). */
    if (h->pre_skip % 960u != 0) {
        return LFAC_ERR_HEADER_FIELD;
    }
    /* A.3: first_section_off must be 0x40 in version 1.0. A later minor
     * may grow the fixed header, so the check applies to minor 0 only. */
    if (h->version_minor == 0 && h->first_section_off != LFAC_HEADER_LEN) {
        return LFAC_ERR_HEADER_FIELD;
    }
    return LFAC_OK;
}

static int memory_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    /* lfac_source_read has already checked the range against size. */
    memcpy(dst, (const uint8_t *)ctx + (size_t)off, len);
    return 0;
}

lfac_source lfac_memory_source(const uint8_t *data, size_t len)
{
    lfac_source s;
    /* The context is only ever read through. The cast drops const because
     * the callback's signature is shared with sources that need it. */
    s.read = memory_read;
    s.ctx = (void *)(uintptr_t)data;
    s.size = len;
    return s;
}
