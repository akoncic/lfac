/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * refdecode: a plain libopus decode of an AUDI body.
 *
 * This is the reference the decoder tests compare lfacdec against.
 * It contains no liblfac: it walks the length-prefixed records itself,
 * starts a fresh decoder at the record it is told to, discards the samples
 * it is told to, and writes the rest. Where to start and how much to
 * discard are computed by the test from A.11's formulas, not by this
 * program and not by the reader under test.
 *
 * usage: refdecode <packets-file> <channels> <first-record> <discard> <count> [--float]
 *
 * discard and count are in samples per channel. Output is raw interleaved
 * PCM on stdout: signed 16-bit little-endian, or 32-bit float with --float.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <opus.h>

#define MAX_FRAME 5760 /* 120 ms at 48 kHz, the most one packet can hold */

static void put_le16(int16_t v, FILE *f)
{
    unsigned char b[2];
    b[0] = (unsigned char)((uint16_t)v & 0xFF);
    b[1] = (unsigned char)((uint16_t)v >> 8);
    fwrite(b, 1, 2, f);
}

static void put_le_float(float v, FILE *f)
{
    uint32_t bits;
    unsigned char b[4];
    memcpy(&bits, &v, 4);
    b[0] = (unsigned char)(bits & 0xFF);
    b[1] = (unsigned char)((bits >> 8) & 0xFF);
    b[2] = (unsigned char)((bits >> 16) & 0xFF);
    b[3] = (unsigned char)(bits >> 24);
    fwrite(b, 1, 4, f);
}

int main(int argc, char **argv)
{
    static opus_int16 pcm16[MAX_FRAME * 2];
    static float pcmf[MAX_FRAME * 2];
    unsigned char *body;
    long len, o = 0, first, discard, count, record = 0;
    int channels, use_float, err = 0;
    OpusDecoder *dec;
    FILE *in;

    if (argc < 6) {
        fputs("usage: refdecode <packets-file> <channels> <first-record> <discard> <count> "
              "[--float]\n", stderr);
        return 3;
    }
    channels = atoi(argv[2]);
    first = strtol(argv[3], NULL, 10);
    discard = strtol(argv[4], NULL, 10);
    count = strtol(argv[5], NULL, 10);
    use_float = argc > 6 && strcmp(argv[6], "--float") == 0;

    in = fopen(argv[1], "rb");
    if (in == NULL || fseek(in, 0, SEEK_END) != 0 || (len = ftell(in)) < 0) {
        fputs("refdecode: cannot read the packets file\n", stderr);
        return 3;
    }
    rewind(in);
    body = malloc((size_t)len + 1);
    if (body == NULL || fread(body, 1, (size_t)len, in) != (size_t)len) {
        fputs("refdecode: cannot read the packets file\n", stderr);
        return 3;
    }
    fclose(in);

    dec = opus_decoder_create(48000, channels, &err);
    if (dec == NULL) {
        return 1;
    }
    while (o + 2 <= len && count > 0) {
        const long plen = body[o] | (body[o + 1] << 8);
        const unsigned char *payload = body + o + 2;
        int n, i, c;

        o += 2 + plen;
        if (o > len) {
            break;
        }
        if (record++ < first) {
            continue; /* a fresh decoder starts at `first`, with no history */
        }
        n = use_float ? opus_decode_float(dec, payload, (opus_int32)plen, pcmf, MAX_FRAME, 0)
                      : opus_decode(dec, payload, (opus_int32)plen, pcm16, MAX_FRAME, 0);
        if (n < 0) {
            fprintf(stderr, "refdecode: record %ld: %s\n", record - 1, opus_strerror(n));
            return 1;
        }
        for (i = 0; i < n && count > 0; i++) {
            if (discard > 0) {
                discard--;
                continue;
            }
            for (c = 0; c < channels; c++) {
                if (use_float) {
                    put_le_float(pcmf[i * channels + c], stdout);
                } else {
                    put_le16(pcm16[i * channels + c], stdout);
                }
            }
            count--;
        }
    }
    free(body);
    opus_decoder_destroy(dec);
    return ferror(stdout) ? 1 : 0;
}
