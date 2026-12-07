/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * META (A.5): the encoder against bytes written out by hand, the
 * requirement that re-encoding a parsed META reproduces the original bytes,
 * and a corruption sweep over the decoder.
 */
#include <string.h>

#include "cbor.h"
#include "lfac/lfac_meta.h"
#include "meta_internal.h"
#include "test_util.h"

static lfac_span sp(const char *s)
{
    lfac_span x;
    x.p = (const uint8_t *)s;
    x.n = strlen(s);
    return x;
}

/* The META of the worked example in docs/packaging-input.md, with a
 * 30-byte stand-in thumbnail. Keys sort by encoded form, so shorter keys
 * come first. Every float is binary64 (D1). */
static const uint8_t thumb[30] = {0xFF, 0xD8, 't', 'h', 'u', 'm', 'b'};
static const uint8_t example_expected[] = {
    0xA5,
    0x65, 't', 'i', 't', 'l', 'e', 0x67, 'E', 'x', 'a', 'm', 'p', 'l', 'e',
    0x67, 'a', 'u', 't', 'h', 'o', 'r', 's', 0x81, 0x69, 'A', '.', ' ', 'W', 'r', 'i', 't', 'e', 'r',
    0x68, 'l', 'a', 'n', 'g', 'u', 'a', 'g', 'e', 0x62, 'e', 'n',
    0x68, 'l', 'o', 'u', 'd', 'n', 'e', 's', 's', 0xA3,
    0x63, 'l', 'r', 'a', 0xFB, 0x40, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,          /* 6.5 */
    0x66, 'i', '_', 'l', 'u', 'f', 's', 0xFB, 0xC0, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* -18.0 */
    0x67, 't', 'p', '_', 'd', 'b', 'f', 's', 0xFB, 0xBF, 0xF3, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, /* -1.2 */
    0x6B, 'c', 'o', 'v', 'e', 'r', '_', 't', 'h', 'u', 'm', 'b', 0x58, 30,
    0xFF, 0xD8, 't', 'h', 'u', 'm', 'b', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static void fill_rich(lfac_meta *m, lfac_span *authors, lfac_kv *ids, lfac_kv *extra)
{
    static const uint8_t extra_array[] = {0x82, 0x01, 0xF6};
    static const uint8_t extra_one[] = {0x01};

    memset(m, 0, sizeof *m);
    m->present = LFAC_META_TITLE | LFAC_META_SUBTITLE | LFAC_META_AUTHORS |
                 LFAC_META_NARRATORS | LFAC_META_PUBLISHER | LFAC_META_LANGUAGE |
                 LFAC_META_IDS | LFAC_META_PUBDATE | LFAC_META_SERIES |
                 LFAC_META_DESCRIPTION | LFAC_META_COVER_THUMB | LFAC_META_COVER_REF |
                 LFAC_META_LOUDNESS | LFAC_META_SPEED_HINT;
    m->title = sp("The Long Way Round");
    m->subtitle = sp("");
    m->publisher = sp("Example House");
    m->language = sp("en-GB");
    m->pubdate = sp("2026-11-29");
    m->description = sp("Two lines.\nAnd a tab\there.");
    authors[0] = sp("A. Writer");
    authors[1] = sp("B. Other");
    m->authors = authors;
    m->n_authors = 2;
    m->narrators = authors;
    m->n_narrators = 1;
    ids[0].key = sp("isbn"), ids[0].value = sp("9780000000002");
    ids[1].key = sp("asin"), ids[1].value = sp("B000000000");
    m->ids = ids;
    m->n_ids = 2;
    m->series_name = sp("Travels");
    m->series_index = 2.0;
    m->cover_thumb.p = thumb;
    m->cover_thumb.n = sizeof thumb;
    m->cover_len = 70000;
    memcpy(m->cover_hash, "\x8C\xB8\x41\xDB\x40\xE6\xAE\x83", 8);
    m->i_lufs = -18.25, m->lra = 7.0, m->tp_dbfs = -1.0;
    m->speed_min = 0.5, m->speed_max = 3.0;
    extra[0].key = sp("zz"), extra[0].value.p = extra_array, extra[0].value.n = sizeof extra_array;
    extra[1].key = sp("a"), extra[1].value.p = extra_one, extra[1].value.n = sizeof extra_one;
    m->extra = extra;
    m->n_extra = 2;
}

int main(void)
{
    lfac_meta m, back;
    lfac_span authors[2];
    lfac_kv ids[2], extra[2];
    uint8_t *body = NULL, *again = NULL;
    size_t len = 0, again_len = 0;
    void *storage = NULL;

    /* 1. The encoder against hand-written bytes. */
    memset(&m, 0, sizeof m);
    m.present = LFAC_META_TITLE | LFAC_META_AUTHORS | LFAC_META_LANGUAGE |
                LFAC_META_LOUDNESS | LFAC_META_COVER_THUMB;
    m.title = sp("Example");
    authors[0] = sp("A. Writer");
    m.authors = authors;
    m.n_authors = 1;
    m.language = sp("en");
    m.i_lufs = -18.0, m.lra = 6.5, m.tp_dbfs = -1.2;
    m.cover_thumb.p = thumb;
    m.cover_thumb.n = sizeof thumb;
    CHECK(lfac_meta_encode(&m, &body, &len) == LFAC_OK);
    CHECK(len == sizeof example_expected);
    CHECK(len == sizeof example_expected && memcmp(body, example_expected, len) == 0);
    free(body);

    /* An empty META is an empty map. */
    memset(&m, 0, sizeof m);
    CHECK(lfac_meta_encode(&m, &body, &len) == LFAC_OK);
    CHECK(len == 1 && body[0] == 0xA0);
    free(body);

    /* 2. Re-encoding a parsed META reproduces the original
     * bytes. Every recognized key and two unknown ones. */
    fill_rich(&m, authors, ids, extra);
    CHECK(lfac_meta_encode(&m, &body, &len) == LFAC_OK);
    CHECK(lfac_meta_decode(body, len, &back, &storage) == LFAC_OK);
    CHECK(back.present == m.present);
    CHECK(back.n_authors == 2 && back.n_narrators == 1 && back.n_ids == 2 && back.n_extra == 2);
    CHECK(back.title.n == m.title.n && memcmp(back.title.p, m.title.p, m.title.n) == 0);
    CHECK(back.subtitle.n == 0);
    CHECK(back.series_index == 2.0 && back.i_lufs == -18.25 && back.speed_max == 3.0);
    CHECK(back.cover_len == 70000 && memcmp(back.cover_hash, m.cover_hash, 8) == 0);
    CHECK(lfac_meta_encode(&back, &again, &again_len) == LFAC_OK);
    CHECK(again_len == len && memcmp(again, body, len) == 0);
    {
        /* The body is already in deterministic form. */
        lfac_buf canon = {0};
        CHECK(lfac_meta_canonical(body, len, &canon) == LFAC_OK);
        CHECK(canon.len == len && memcmp(canon.p, body, len) == 0);
        lfac_buf_free(&canon);
        CHECK(lfac_meta_text_valid(body, len) == 1);
    }
    free(again);
    lfac_meta_free(&back, storage);

    /* 3. A sweep over the decoder: every byte of that body set to every
     * value. Nothing may read out of bounds, and the functions must agree
     * with each other: a body that is not well-formed is never decoded. */
    {
        uint8_t *bad = malloc(len);
        size_t at;
        unsigned v;
        CHECK(bad != NULL);
        for (at = 0; bad != NULL && at < len; at++) {
            for (v = 0; v < 256; v++) {
                unsigned tags = 0;
                lfac_status wf, dec;
                memcpy(bad, body, len);
                bad[at] = (uint8_t)v;
                wf = lfac_meta_wellformed(bad, len, &tags);
                dec = lfac_meta_decode(bad, len, &back, &storage);
                if (wf != LFAC_OK) {
                    CHECK(dec == LFAC_ERR_CBOR);
                } else {
                    lfac_buf canon = {0};
                    lfac_status cn = lfac_meta_canonical(bad, len, &canon);
                    (void)lfac_meta_text_valid(bad, len);
                    /* A repeated key is the one way a well-formed map
                     * fails to have a deterministic form. */
                    CHECK(cn == LFAC_OK || cn == LFAC_ERR_CBOR);
                    CHECK(dec == LFAC_OK || dec == LFAC_ERR_META_TYPE || dec == LFAC_ERR_CBOR);
                    if (tags != 0) {
                        CHECK(dec != LFAC_OK);
                    }
                    lfac_buf_free(&canon);
                }
                lfac_meta_free(&back, storage);
                storage = NULL;
            }
        }
        free(bad);
    }
    free(body);

    /* 4. A body that is not deterministic decodes to the same values and
     * re-encodes in deterministic form. */
    {
        static const uint8_t loose[] = {
            0xBF,                                              /* indefinite map */
            0x65, 't', 'i', 't', 'l', 'e',
            0x7F, 0x63, 'E', 'x', 'a', 0x64, 'm', 'p', 'l', 'e', 0xFF, /* in two chunks */
            0x66, 's', 'e', 'r', 'i', 'e', 's', 0xA2,
            0x65, 'i', 'n', 'd', 'e', 'x', 0xF9, 0x40, 0x00,   /* 2.0 as a half float */
            0x64, 'n', 'a', 'm', 'e', 0x61, 'S',
            0xFF};
        static const uint8_t tight[] = {
            0xA2,
            0x65, 't', 'i', 't', 'l', 'e', 0x67, 'E', 'x', 'a', 'm', 'p', 'l', 'e',
            0x66, 's', 'e', 'r', 'i', 'e', 's', 0xA2,
            0x64, 'n', 'a', 'm', 'e', 0x61, 'S',
            0x65, 'i', 'n', 'd', 'e', 'x', 0xFB, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        CHECK(lfac_meta_decode(loose, sizeof loose, &back, &storage) == LFAC_OK);
        CHECK(back.title.n == 7 && memcmp(back.title.p, "Example", 7) == 0);
        CHECK(back.series_index == 2.0);
        CHECK(lfac_meta_encode(&back, &again, &again_len) == LFAC_OK);
        CHECK(again_len == sizeof tight && memcmp(again, tight, sizeof tight) == 0);
        free(again);
        lfac_meta_free(&back, storage);
    }

    /* 5. Half floats widen exactly: 1.0, -2.0, the smallest subnormal,
     * and infinity. */
    {
        static const struct {
            uint8_t in[3];
            uint8_t out[9];
        } cases[] = {
            {{0xF9, 0x3C, 0x00}, {0xFB, 0x3F, 0xF0, 0, 0, 0, 0, 0, 0}},
            {{0xF9, 0xC0, 0x00}, {0xFB, 0xC0, 0x00, 0, 0, 0, 0, 0, 0}},
            {{0xF9, 0x00, 0x01}, {0xFB, 0x3E, 0x70, 0, 0, 0, 0, 0, 0}},
            {{0xF9, 0x7C, 0x00}, {0xFB, 0x7F, 0xF0, 0, 0, 0, 0, 0, 0}},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            lfac_buf out = {0};
            size_t pos = 0;
            CHECK(lfac_cbor_canonical(cases[i].in, 3, &pos, &out) == LFAC_OK);
            CHECK(out.len == 9 && memcmp(out.p, cases[i].out, 9) == 0);
            lfac_buf_free(&out);
        }
    }

    return TEST_RESULT();
}
