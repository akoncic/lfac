/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Span streams (A.8), anchor streams (A.9) and audio-to-text translation.
 *
 * Everything decoded here came out of a file, so every length is checked
 * against the bytes that remain before it is used, and a stream that
 * fails anywhere yields nothing at all (A.15: a chunk is skipped, not
 * partly consumed).
 */
#include "lfac/lfac_text.h"

#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "varint.h"

static void put_varint(lfac_buf *b, uint32_t v)
{
    uint8_t t[LFAC_VARINT_MAX_LEN];
    lfac_buf_put(b, t, lfac_varint_encode(v, t));
}

static lfac_status take(lfac_buf *b, uint8_t **out, size_t *out_len)
{
    if (b->failed) {
        lfac_buf_free(b);
        return LFAC_ERR_NOMEM;
    }
    if (b->p == NULL) {
        /* An empty stream is a valid one. Give the caller something to
         * free. */
        b->p = malloc(1);
        if (b->p == NULL) {
            return LFAC_ERR_NOMEM;
        }
    }
    *out = b->p;
    *out_len = b->len;
    return LFAC_OK;
}

/* A forward reader over a decompressed chunk. */
typedef struct cursor {
    const uint8_t *p;
    size_t n, o;
} cursor;

static lfac_status get_varint(cursor *c, uint32_t *v)
{
    size_t used = 0;
    const lfac_status st = lfac_varint_decode(c->p + c->o, c->n - c->o, v, &used);
    if (st == LFAC_OK) {
        c->o += used;
    }
    return st;
}

/* ---- spans --------------------------------------------------------------- */

lfac_status lfac_span_stream_encode(const lfac_text_span *spans, size_t count, int word_level,
                                    uint8_t **out, size_t *out_len)
{
    lfac_buf b = {0};
    size_t i;
    uint32_t w;

    for (i = 0; i < count; i++) {
        const lfac_text_span *s = &spans[i];
        put_varint(&b, s->start_delta_ms);
        put_varint(&b, s->dur_ms);
        put_varint(&b, s->text_len);
        lfac_buf_put(&b, s->text, s->text_len);
        if (!word_level) {
            continue;
        }
        /* word_count is present iff granularity is 0x02, and may be 0. */
        put_varint(&b, s->word_count);
        for (w = 0; w < s->word_count; w++) {
            const lfac_word *wd = &s->words[w];
            if (wd->off > s->text_len || wd->len > s->text_len - wd->off) {
                lfac_buf_free(&b);
                return LFAC_ERR_REJECTED;
            }
            put_varint(&b, wd->start_delta_ms);
            put_varint(&b, wd->off);
            put_varint(&b, wd->len);
        }
    }
    return take(&b, out, out_len);
}

/*
 * One pass over a span stream. With out NULL it only validates and
 * counts, which is how the arrays are sized without trusting any count
 * the stream states.
 */
static lfac_status walk_spans(const uint8_t *raw, size_t n, int word_level, lfac_text_span *out,
                              lfac_word *words, size_t *n_spans, size_t *n_words)
{
    cursor c = {raw, n, 0};
    size_t spans = 0, word_total = 0;
    uint64_t at = 0;

    while (c.o < c.n) {
        uint32_t start_delta, dur, text_len, word_count = 0, w;
        const uint8_t *text;
        lfac_status st;

        if ((st = get_varint(&c, &start_delta)) != LFAC_OK ||
            (st = get_varint(&c, &dur)) != LFAC_OK ||
            (st = get_varint(&c, &text_len)) != LFAC_OK) {
            return st;
        }
        /* A.8: text_len must fit within the bytes remaining. */
        if (text_len > c.n - c.o) {
            return LFAC_ERR_TRUNCATED;
        }
        text = c.p + c.o;
        c.o += text_len;
        if (word_level && (st = get_varint(&c, &word_count)) != LFAC_OK) {
            return st;
        }
        /* Each word is at least three bytes, so a count the remaining
         * bytes cannot hold is refused before it is looped over. */
        if (word_count > (c.n - c.o) / 3) {
            return LFAC_ERR_TRUNCATED;
        }
        at += start_delta;
        if (out != NULL) {
            out[spans].start_delta_ms = start_delta;
            out[spans].start_ms = at;
            out[spans].dur_ms = dur;
            out[spans].text = text;
            out[spans].text_len = text_len;
            out[spans].words = word_count ? words + word_total : NULL;
            out[spans].word_count = word_count;
        }
        for (w = 0; w < word_count; w++) {
            uint32_t w_start, w_off, w_len;
            if ((st = get_varint(&c, &w_start)) != LFAC_OK ||
                (st = get_varint(&c, &w_off)) != LFAC_OK ||
                (st = get_varint(&c, &w_len)) != LFAC_OK) {
                return st;
            }
            /* A.8: w_off + w_len <= text_len, without the sum wrapping. */
            if (w_off > text_len || w_len > text_len - w_off) {
                return LFAC_ERR_CHUNK_STREAM;
            }
            if (out != NULL) {
                words[word_total].start_delta_ms = w_start;
                words[word_total].off = w_off;
                words[word_total].len = w_len;
            }
            word_total++;
        }
        spans++;
    }
    *n_spans = spans;
    *n_words = word_total;
    return LFAC_OK;
}

lfac_status lfac_span_stream_decode(const uint8_t *raw, size_t raw_len, int word_level,
                                    lfac_transcript *out)
{
    size_t n_spans = 0, n_words = 0;
    lfac_status st;

    memset(out, 0, sizeof *out);
    st = walk_spans(raw, raw_len, word_level, NULL, NULL, &n_spans, &n_words);
    if (st != LFAC_OK) {
        return st;
    }
    out->raw = malloc(raw_len ? raw_len : 1);
    out->spans = malloc((n_spans ? n_spans : 1) * sizeof *out->spans);
    out->words = malloc((n_words ? n_words : 1) * sizeof *out->words);
    if (out->raw == NULL || out->spans == NULL || out->words == NULL) {
        lfac_transcript_free(out);
        return LFAC_ERR_NOMEM;
    }
    if (raw_len > 0) {
        memcpy(out->raw, raw, raw_len);
    }
    /* The second pass cannot fail: it reads the bytes the first accepted. */
    (void)walk_spans(out->raw, raw_len, word_level, out->spans, out->words, &n_spans, &n_words);
    out->count = n_spans;
    return LFAC_OK;
}

void lfac_transcript_free(lfac_transcript *t)
{
    free(t->spans);
    free(t->words);
    free(t->raw);
    memset(t, 0, sizeof *t);
}

/* ---- anchors ------------------------------------------------------------- */

lfac_status lfac_anchor_stream_encode(const lfac_anchor *anchors, size_t count, uint8_t **out,
                                      size_t *out_len)
{
    lfac_buf b = {0};
    size_t i;

    for (i = 0; i < count; i++) {
        put_varint(&b, anchors[i].audio_delta_ms);
        lfac_buf_put_u8(&b, anchors[i].aflags);
        put_varint(&b, anchors[i].locator_len);
        lfac_buf_put(&b, anchors[i].locator, anchors[i].locator_len);
    }
    return take(&b, out, out_len);
}

static lfac_status walk_anchors(const uint8_t *raw, size_t n, lfac_anchor *out, size_t *count)
{
    cursor c = {raw, n, 0};
    size_t anchors = 0;
    uint64_t at = 0;

    while (c.o < c.n) {
        uint32_t delta, locator_len;
        uint8_t aflags;
        lfac_status st;

        if ((st = get_varint(&c, &delta)) != LFAC_OK) {
            return st;
        }
        if (c.o >= c.n) {
            return LFAC_ERR_TRUNCATED;
        }
        aflags = c.p[c.o++];
        if ((st = get_varint(&c, &locator_len)) != LFAC_OK) {
            return st;
        }
        /* A.9: locator_len must fit within the bytes remaining. */
        if (locator_len > c.n - c.o) {
            return LFAC_ERR_TRUNCATED;
        }
        /* A.9 and CHUNK-STREAM-VALID. Reserved bits are ignored: a reader
         * does not act on reserved fields (A.1). */
        if ((aflags & LFAC_ANCHOR_AUDIO_ONLY) && (aflags & LFAC_ANCHOR_TEXT_ONLY)) {
            return LFAC_ERR_CHUNK_STREAM;
        }
        if ((aflags & LFAC_ANCHOR_AUDIO_ONLY) && locator_len != 0) {
            return LFAC_ERR_CHUNK_STREAM;
        }
        if ((aflags & LFAC_ANCHOR_TEXT_ONLY) && delta != 0) {
            return LFAC_ERR_CHUNK_STREAM;
        }
        at += delta;
        if (out != NULL) {
            out[anchors].audio_delta_ms = delta;
            out[anchors].audio_ms = at;
            out[anchors].aflags = aflags;
            out[anchors].locator = c.p + c.o;
            out[anchors].locator_len = locator_len;
        }
        c.o += locator_len;
        anchors++;
    }
    *count = anchors;
    return LFAC_OK;
}

lfac_status lfac_anchor_stream_decode(const uint8_t *raw, size_t raw_len, lfac_anchor_list *out)
{
    size_t count = 0;
    lfac_status st;

    memset(out, 0, sizeof *out);
    st = walk_anchors(raw, raw_len, NULL, &count);
    if (st != LFAC_OK) {
        return st;
    }
    out->raw = malloc(raw_len ? raw_len : 1);
    out->anchors = malloc((count ? count : 1) * sizeof *out->anchors);
    if (out->raw == NULL || out->anchors == NULL) {
        lfac_anchor_list_free(out);
        return LFAC_ERR_NOMEM;
    }
    if (raw_len > 0) {
        memcpy(out->raw, raw, raw_len);
    }
    (void)walk_anchors(out->raw, raw_len, out->anchors, &count);
    out->count = count;
    return LFAC_OK;
}

void lfac_anchor_list_free(lfac_anchor_list *a)
{
    free(a->anchors);
    free(a->raw);
    memset(a, 0, sizeof *a);
}

const lfac_anchor *lfac_anchors_audio_to_text(const lfac_anchor_list *a, uint64_t t_ms)
{
    size_t i, governing = SIZE_MAX;

    /* The last anchor at or before t, skipping TEXT_ONLY ones. Anchors
     * are in audio order, so the scan can stop at the first one past t. */
    for (i = 0; i < a->count && a->anchors[i].audio_ms <= t_ms; i++) {
        if (!(a->anchors[i].aflags & LFAC_ANCHOR_TEXT_ONLY)) {
            governing = i;
        }
    }
    if (governing == SIZE_MAX) {
        return NULL;
    }
    /* In a span with no text counterpart, clamp to the nearest earlier
     * anchor that carries neither flag. The search stays inside this
     * chunk: the previous chapter's is never consulted. */
    for (i = governing + 1; i-- > 0;) {
        if (!(a->anchors[i].aflags & (LFAC_ANCHOR_AUDIO_ONLY | LFAC_ANCHOR_TEXT_ONLY))) {
            return &a->anchors[i];
        }
    }
    return NULL;
}
