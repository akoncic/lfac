/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: the META CBOR reader.
 *
 * It is hand-written, it must walk arbitrary nested CBOR to preserve
 * unknown keys, and it is the riskiest parser in the tree.
 * The input is a META body.
 */
#include "fuzz_common.h"
#include "lfac/lfac_meta.h"
#include "buf.h"
#include "meta_internal.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    lfac_meta meta;
    void *storage = NULL;
    unsigned tags = 0;
    lfac_span value;

    /* The checker's path. Its later steps state that the body must
     * already be well-formed, so they run only when this one passes, as
     * they do in lfacconform. */
    if (lfac_meta_wellformed(data, size, &tags) == LFAC_OK) {
        (void)lfac_meta_text_valid(data, size);
        (void)lfac_meta_find(data, size, "title", &value);
        (void)lfac_meta_find(data, size, "cover_ref", &value);
        {
            lfac_buf out = {0};
            (void)lfac_meta_canonical(data, size, &out);
            lfac_buf_free(&out);
        }
    }
    /* The reader's path, on anything at all. */
    if (lfac_meta_decode(data, size, &meta, &storage) == LFAC_OK) {
        /* What decoded must encode again without reading outside what
         * the decoder handed back. */
        uint8_t *body = NULL;
        size_t n = 0;
        if (lfac_meta_encode(&meta, &body, &n) == LFAC_OK) {
            free(body);
        }
        lfac_meta_free(&meta, storage);
    }
    return 0;
}
