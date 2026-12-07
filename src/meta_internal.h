/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * META helpers shared by the library and the conformance checker. Not
 * installed.
 */
#ifndef LFAC_SRC_META_INTERNAL_H
#define LFAC_SRC_META_INTERNAL_H

#include "buf.h"
#include "lfac/lfac_meta.h"

/*
 * META-WELLFORMED (A.15): the body is exactly one well-formed CBOR map
 * whose keys are text strings. *tags receives the number of CBOR tags
 * anywhere in it.
 */
lfac_status lfac_meta_wellformed(const uint8_t *body, size_t len, unsigned *tags);

/*
 * The body as a conforming writer would have encoded it: recognized keys
 * and their values in LFAC deterministic form, unknown keys' values copied
 * verbatim, pairs sorted. The body must already be well-formed. A repeated
 * key is LFAC_ERR_CBOR.
 *
 * Unknown values are not re-encoded: A.5 says they are preserved as their
 * original bytes. A.5 does not say whether such a value must itself be in
 * deterministic form. This code asks only that it be well-formed and
 * untagged, as docs/packaging-input.md does (docs/design-notes.md).
 */
lfac_status lfac_meta_canonical(const uint8_t *body, size_t len, lfac_buf *out);

/*
 * Find the value of a top-level key in a well-formed body. Returns 1 and
 * the encoded value, or 0 if the key is absent.
 */
int lfac_meta_find(const uint8_t *body, size_t len, const char *key, lfac_span *value);

/*
 * The META part of TEXT-UTF8: every text string inside the value of a
 * recognized key is valid UTF-8 with no leading byte-order mark. The body
 * must already be well-formed. Works whatever the types are, so a map that
 * fails META-KEYS-VALID can still be checked. Returns 1 if all are valid,
 * 0 if one is not, -1 if memory ran out.
 */
int lfac_meta_text_valid(const uint8_t *body, size_t len);

#endif /* LFAC_SRC_META_INTERNAL_H */
