/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/**
 * @file
 * Protection (A.6): the in-place pass that applies or removes it, and the
 * reader's use of keys.
 *
 * Protection changes no offset and moves no byte. It touches the fixed
 * header, PROT, AUDI payloads, the chunk bodies of sections that elected
 * chunk encryption, FOOT record 0x02 and the footer hash, and nothing
 * else.
 */
#ifndef LFAC_LFAC_PROTECT_H
#define LFAC_LFAC_PROTECT_H

#include <stddef.h>
#include <stdint.h>

#include "lfac/lfac.h"
#include "lfac/lfac_read.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A file that can be read and written at any offset. write() stores len
 * bytes at off and returns 0, or non-zero on failure. It never grows the
 * file. */
typedef struct lfac_rw {
    lfac_source src;
    int (*write)(void *ctx, uint64_t off, const void *data, size_t len);
} lfac_rw;

typedef struct lfac_key {
    uint8_t key_id[16];
    uint8_t key[16];
} lfac_key;

#define LFAC_SCHEME_NONE 0x00u
#define LFAC_SCHEME_FULL 0x01u      /**< AES-128-CTR over each whole payload */
#define LFAC_SCHEME_SUBSAMPLE 0x02u /**< over the first subsample_enc_len bytes */

typedef struct lfac_protect_params {
    uint8_t scheme;             /**< LFAC_SCHEME_FULL or LFAC_SCHEME_SUBSAMPLE */
    uint16_t subsample_enc_len; /**< scheme 0x02 only, at least 16. 0 otherwise */
    uint8_t nonce[8];
    /** One per key slot, in key_ids order: one for a per-title file,
     * chapter_count for a per-chapter one. Key IDs come from here. They
     * are never invented. */
    const lfac_key *keys;
    size_t n_keys;
} lfac_protect_params;

/**
 * Protect a canonical file in place, in A.6's step order. Everything is
 * checked before the first byte is written, so LFAC_ERR_REJECTED means
 * the file is untouched: it is already protected, the keys do not fit
 * its key slots, its footer cannot be kept current, or an encrypted
 * chunk would begin with the zstd magic and so fail CHUNK-ENC-CONJUNCTION.
 *
 * An I/O failure part way through leaves the file in an undefined state.
 * A caller that cares works on a copy and renames it.
 */
lfac_status lfac_protect(const lfac_rw *f, const lfac_protect_params *params);

/**
 * The exact inverse. It needs nothing but the keys: the scheme, the nonce
 * and the chunk-encryption election are all in the file. Keys are matched
 * to slots by ID. LFAC_ERR_NO_KEY if a slot's key is not among them.
 */
lfac_status lfac_unprotect(const lfac_rw *f, const lfac_key *keys, size_t n_keys);

/** ---- the reader's view ------------------------------------------------- */

typedef struct lfac_protection {
    uint8_t scheme;
    uint8_t key_granularity; /**< 0 one key per title, 1 one per chapter */
    uint16_t subsample_enc_len;
    uint16_t key_count;
    const uint8_t *key_ids; /**< key_count x 16 bytes */
} lfac_protection;

/**
 * Read PROT, and the chapter table that per-chapter key spans are defined
 * by. LFAC_ERR_PROT if the section does not hold what its key_count says,
 * or names a scheme or granularity 1.0 does not define.
 */
lfac_status lfac_reader_load_protection(lfac_reader *r);
const lfac_protection *lfac_reader_protection(const lfac_reader *r);

/** Offer a key. It is kept for every slot whose key ID matches, and is
 * ignored if none does. Call after lfac_reader_load_protection. */
void lfac_reader_add_key(lfac_reader *r, const lfac_key *key);

/** The key slot that protects chapter k's audio and its chunks: k under
 * per-chapter granularity, 0 under per-title. */
size_t lfac_reader_chapter_slot(const lfac_reader *r, size_t k);
int lfac_reader_holds_slot(const lfac_reader *r, size_t slot);

/**
 * The chapter whose key protects packet s: the last k with P(k) <= s,
 * where P(k) = floor(start_ms / 20) (A.6). Spans are on the packet
 * lattice, not chapter time.
 */
size_t lfac_reader_packet_chapter(const lfac_reader *r, uint64_t s);
/** P(k). */
uint64_t lfac_reader_chapter_first_packet(const lfac_reader *r, size_t k);

/**
 * Decrypt one payload in place, given its sequence number. The key is
 * selected per packet, so a sequential caller re-keys at every P(k)
 * without knowing it. Does nothing in an unprotected file.
 * LFAC_ERR_NO_KEY if the key for that packet's chapter is not held.
 */
lfac_status lfac_reader_decrypt_packet(lfac_reader *r, uint64_t s, uint8_t *payload,
                                       size_t plen);

#ifdef __cplusplus
}
#endif

#endif /**< LFAC_LFAC_PROTECT_H */
