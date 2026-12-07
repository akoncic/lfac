/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Fuzz target: chunk streams, after decompression.
 *
 * The input is a decompressed chunk. It is parsed as a span stream at
 * both granularities and as an anchor stream. Every varint, length and
 * word range in it comes from the input (A.1, A.8, A.9). What decodes is
 * read back in full, encoded again, and compared: a stream that decoded
 * must be one the encoder reproduces.
 */
#include "fuzz_common.h"
#include "lfac/lfac_text.h"

static void spans(const uint8_t *data, size_t size, int word_level)
{
    lfac_transcript t;
    uint8_t *again = NULL;
    size_t n = 0, i, k;
    uint32_t w;

    if (lfac_span_stream_decode(data, size, word_level, &t) != LFAC_OK) {
        return;
    }
    for (i = 0; i < t.count; i++) {
        size_t sum = 0;
        for (k = 0; k < t.spans[i].text_len; k++) {
            sum += t.spans[i].text[k];
        }
        for (w = 0; w < t.spans[i].word_count; w++) {
            const lfac_word *wd = &t.spans[i].words[w];
            if (wd->len > 0) {
                sum += t.spans[i].text[wd->off] + t.spans[i].text[wd->off + wd->len - 1];
            }
        }
        (void)sum;
    }
    if (lfac_span_stream_encode(t.spans, t.count, word_level, &again, &n) == LFAC_OK) {
        if (n != size || (n > 0 && memcmp(again, data, n) != 0)) {
            abort(); /* decode and encode disagree */
        }
        free(again);
    }
    lfac_transcript_free(&t);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint64_t times[] = {0, 1, 1000, 100000, UINT64_MAX};
    lfac_anchor_list a;
    uint8_t *raw = NULL;
    size_t i;

    spans(data, size, 0);
    spans(data, size, 1);
    if (lfac_anchor_stream_decode(data, size, &a) == LFAC_OK) {
        uint8_t *again = NULL;
        size_t n = 0;
        for (i = 0; i < sizeof times / sizeof times[0]; i++) {
            const lfac_anchor *hit = lfac_anchors_audio_to_text(&a, times[i]);
            if (hit != NULL && (hit->aflags & 3u) != 0) {
                abort(); /* a position must carry neither flag (A.9) */
            }
        }
        if (lfac_anchor_stream_encode(a.anchors, a.count, &again, &n) == LFAC_OK) {
            if (n != size || (n > 0 && memcmp(again, data, n) != 0)) {
                abort();
            }
            free(again);
        }
        lfac_anchor_list_free(&a);
    }
    /* The same bytes as a compressed chunk: the frame rules and zstd. The
     * claimed raw_len is taken from the input too. */
    if (size >= 4) {
        const uint32_t raw_len = lfac_load_le32(data) & 0xFFFFFu;
        if (lfac_chunk_decompress(data + 4, size - 4, raw_len, &raw) == LFAC_OK) {
            free(raw);
        }
    }
    return 0;
}
