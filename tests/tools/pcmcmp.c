/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * pcmcmp: compare two 16-bit PCM streams.
 *
 * For the seek position check: a seek cannot be compared
 * with a decode from zero sample for sample, because a decoder that starts
 * mid-stream converges toward the continuous decode and does not reach it
 * for hundreds of milliseconds. What can be checked is that the two are
 * aligned, and close.
 *
 * usage: pcmcmp <a.raw> <b.raw> <channels> [max-lag]
 *
 * Both files are raw signed 16-bit little-endian, interleaved, the same
 * length. Prints one JSON object:
 *   best_lag      the shift of b against a, in samples per channel, that
 *                 maximizes their correlation. 0 means aligned.
 *   err_db        the error at lag 0, 10 log10(sum (a-b)^2 / sum a^2).
 *   per_packet_db the same, for each 960-sample packet in turn.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static double *load(const char *path, int channels, long *frames)
{
    FILE *f = fopen(path, "rb");
    long len, i;
    unsigned char *raw;
    double *mono;
    int c;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    raw = malloc((size_t)len + 1);
    if (raw == NULL || fread(raw, 1, (size_t)len, f) != (size_t)len) {
        free(raw);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *frames = len / (2 * channels);
    mono = malloc((size_t)(*frames + 1) * sizeof *mono);
    if (mono == NULL) {
        free(raw);
        return NULL;
    }
    /* Channels are summed: alignment is the same for all of them. */
    for (i = 0; i < *frames; i++) {
        double s = 0;
        for (c = 0; c < channels; c++) {
            const unsigned char *p = raw + (i * channels + c) * 2;
            s += (int16_t)(uint16_t)(p[0] | (p[1] << 8));
        }
        mono[i] = s;
    }
    free(raw);
    return mono;
}

static double err_db(const double *a, const double *b, long from, long to)
{
    double num = 0, den = 0;
    long i;
    for (i = from; i < to; i++) {
        num += (a[i] - b[i]) * (a[i] - b[i]);
        den += a[i] * a[i];
    }
    if (num == 0) {
        return -200.0; /* identical */
    }
    if (den == 0) {
        return 200.0; /* nothing to be relative to */
    }
    return 10.0 * log10(num / den);
}

int main(int argc, char **argv)
{
    long na = 0, nb = 0, n, lag, best_lag = 0, max_lag, i, p;
    double *a, *b, best = -1e300;
    int channels;

    if (argc < 4) {
        fputs("usage: pcmcmp <a.raw> <b.raw> <channels> [max-lag]\n", stderr);
        return 3;
    }
    channels = atoi(argv[3]);
    max_lag = argc > 4 ? strtol(argv[4], NULL, 10) : 480;
    a = load(argv[1], channels, &na);
    b = load(argv[2], channels, &nb);
    if (a == NULL || b == NULL || na != nb || na <= 2 * max_lag) {
        fputs("pcmcmp: the inputs are unreadable, of different length, or too short\n", stderr);
        free(a);
        free(b);
        return 3;
    }
    n = na;

    /* Correlate over the middle of the window, so that every lag sees the
     * same number of samples. */
    for (lag = -max_lag; lag <= max_lag; lag++) {
        double sum = 0;
        for (i = max_lag; i < n - max_lag; i++) {
            sum += a[i] * b[i + lag];
        }
        if (sum > best) {
            best = sum;
            best_lag = lag;
        }
    }

    printf("{\"best_lag\":%ld,\"err_db\":%.2f,\"per_packet_db\":[", best_lag, err_db(a, b, 0, n));
    for (p = 0; (p + 1) * 960 <= n; p++) {
        printf("%s%.1f", p ? "," : "", err_db(a, b, p * 960, (p + 1) * 960));
    }
    printf("]}\n");
    /* The tests run this under LeakSanitizer, which turns memory still held
     * at exit into a failing status. */
    free(a);
    free(b);
    return 0;
}
