/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * mkpackets: make the checked-in Opus packet fixtures.
 *
 * A one-off program against the pinned libopus. It
 * synthesizes a speech-like signal, encodes it the way A.10 requires, and
 * writes the packets as an AUDI body: a run of records, each a u16
 * little-endian plen followed by plen payload bytes.
 *
 * The output is committed under tests/fixtures/packets/ and is not rebuilt
 * by the test suite. Encoder output depends on the libopus version and on
 * the floating-point behavior of the machine, and a fixture that changed
 * under the tests would be no fixture. See the README beside the packets
 * for the exact commands and checksums.
 *
 * This is not lfacenc. It has no profile, no classifier and no loudness
 * stage. It exists so that the container tests have real packets without an encoder.
 *
 * usage: mkpackets <mono|stereo> <source-samples> <output-file>
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <opus.h>

#define RATE 48000
#define FRAME 960 /* 20 ms at 48 kHz: the only frame size A.10 allows */
#define PI 3.14159265358979323846

/* A fixed generator, so the signal is the same on every run. */
static uint32_t lcg_state = 0x1F2E3D4Cu;

static double noise(void)
{
    lcg_state = lcg_state * 1664525u + 1013904223u;
    return (double)(lcg_state >> 8) / 8388608.0 - 1.0; /* [-1, 1) */
}

/*
 * One sample of something a speech codec treats as speech: a pitched
 * source with a slowly wandering fundamental, three moving formant-like
 * emphases, breath noise, a syllable-rate envelope, and pauses. It is not
 * periodic, which the seek position test needs: a tone would line up with
 * itself at many offsets.
 *
 * The pauses are room tone, not digital silence, and one of them is long
 * enough for DTX to engage (A.10).
 */
static double voice(long n, int channel)
{
    static double phase[2] = {0, 0};
    const double t = (double)n / RATE;
    /* Phrases of about 2.3 s, each ending in a pause. Every third pause
     * is long. */
    const double phrase_len = 2.3;
    const long phrase = (long)(t / phrase_len);
    const double in_phrase = t - (double)phrase * phrase_len;
    const double pause_len = (phrase % 3 == 1) ? 0.75 : 0.32;
    const double room = 0.0008 * noise();
    double f0, syllable, s = 0;
    int k;

    if (in_phrase > phrase_len - pause_len) {
        return room;
    }
    f0 = 118.0 + 22.0 * sin(2 * PI * 0.31 * t) + 9.0 * sin(2 * PI * 1.7 * t) +
         (channel ? 3.0 : 0.0);
    phase[channel] += 2 * PI * f0 / RATE;
    if (phase[channel] > 2 * PI) {
        phase[channel] -= 2 * PI;
    }
    for (k = 1; k <= 24; k++) {
        const double f = k * f0;
        /* Three emphases that drift, standing in for formants. */
        const double f1 = 520 + 180 * sin(2 * PI * 0.9 * t);
        const double f2 = 1500 + 420 * sin(2 * PI * 0.6 * t + 1.0);
        const double f3 = 2600 + 250 * sin(2 * PI * 0.4 * t + 2.0);
        const double w = exp(-pow((f - f1) / 160, 2)) + 0.6 * exp(-pow((f - f2) / 240, 2)) +
                         0.3 * exp(-pow((f - f3) / 320, 2)) + 0.02;
        s += w * sin(k * phase[channel]);
    }
    syllable = 0.55 + 0.45 * sin(2 * PI * 3.7 * t + 0.5 * sin(2 * PI * 0.8 * t));
    return 0.22 * syllable * s + 0.012 * syllable * noise() + room;
}

static int ctl_ok(int rc, const char *what)
{
    if (rc != OPUS_OK) {
        fprintf(stderr, "mkpackets: %s: %s\n", what, opus_strerror(rc));
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    int channels, err = 0, ok;
    long source, head_pad, total_in, frames, f, n;
    opus_int32 lookahead = 0;
    OpusEncoder *enc;
    FILE *out;
    opus_int16 *pcm;
    unsigned char packet[4000];
    long bytes = 0, dtx = 0;

    if (argc != 4 || (strcmp(argv[1], "mono") != 0 && strcmp(argv[1], "stereo") != 0)) {
        fputs("usage: mkpackets <mono|stereo> <source-samples> <output-file>\n", stderr);
        return 3;
    }
    channels = strcmp(argv[1], "stereo") == 0 ? 2 : 1;
    source = strtol(argv[2], NULL, 10);
    if (source <= 0) {
        fputs("mkpackets: source-samples must be positive\n", stderr);
        return 3;
    }

    enc = opus_encoder_create(RATE, channels, OPUS_APPLICATION_VOIP, &err);
    if (enc == NULL || err != OPUS_OK) {
        fprintf(stderr, "mkpackets: encoder: %s\n", opus_strerror(err));
        return 1;
    }
    ok = ctl_ok(opus_encoder_ctl(enc, OPUS_SET_BITRATE(channels == 2 ? 28000 : 16000)), "bitrate") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_VBR(1)), "vbr") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(0)), "vbr constraint") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(10)), "complexity") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)), "signal") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_SUPERWIDEBAND)),
                "bandwidth") &&
         ctl_ok(opus_encoder_ctl(enc, OPUS_SET_DTX(1)), "dtx") &&
         /* A.10: the packager must query the priming length and must not
          * assume a value. */
         ctl_ok(opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&lookahead)), "lookahead");
    if (!ok) {
        return 1;
    }

    /* A.10: prepend (960 - (L mod 960)) mod 960 samples of digital
     * silence, so the priming region ends exactly on a record boundary.
     * pre_skip is then the padding plus the lookahead: a whole number of
     * records. */
    head_pad = (FRAME - (lookahead % FRAME)) % FRAME;
    /* The decoder's output is the encoder's input delayed by L. The
     * content therefore ends at media sample head_pad + L + source, and
     * the payload needs enough whole records to reach it. The tail is
     * padded with digital silence (A.13). */
    frames = (head_pad + lookahead + source + FRAME - 1) / FRAME;
    total_in = frames * FRAME;

    pcm = malloc((size_t)FRAME * (size_t)channels * sizeof *pcm);
    out = fopen(argv[3], "wb");
    if (pcm == NULL || out == NULL) {
        fputs("mkpackets: cannot allocate or open the output\n", stderr);
        return 1;
    }

    n = 0;
    for (f = 0; f < frames; f++) {
        int i, c;
        opus_int32 len;
        unsigned char plen[2];

        for (i = 0; i < FRAME; i++, n++) {
            const long src = n - head_pad;
            for (c = 0; c < channels; c++) {
                double v = (src >= 0 && src < source) ? voice(src, c) : 0.0;
                long q = lround(v * 32767.0);
                pcm[i * channels + c] = (opus_int16)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
            }
        }
        len = opus_encode(enc, pcm, FRAME, packet, (opus_int32)sizeof packet);
        if (len < 1) {
            fprintf(stderr, "mkpackets: encode: %s\n", opus_strerror(len));
            return 1;
        }
        /* DTX packets are stored, not dropped, whatever the encoder
         * advises about transmission (A.10). */
        dtx += len <= 2;
        plen[0] = (unsigned char)(len & 0xFF);
        plen[1] = (unsigned char)(len >> 8);
        if (fwrite(plen, 1, 2, out) != 2 || fwrite(packet, 1, (size_t)len, out) != (size_t)len) {
            fputs("mkpackets: write failed\n", stderr);
            return 1;
        }
        bytes += 2 + len;
    }
    (void)total_in;
    if (fclose(out) != 0) {
        fputs("mkpackets: write failed\n", stderr);
        return 1;
    }

    /* What a packaging input for these packets needs to say. */
    printf("{\"libopus\":\"%s\",\"channels\":%d,\"lookahead\":%d,\"head_pad\":%ld,"
           "\"pre_skip\":%ld,\"source_samples\":%ld,\"records\":%ld,\"dtx_records\":%ld,"
           "\"total_samples\":%ld,\"duration_ms\":%ld,\"body_bytes\":%ld}\n",
           opus_get_version_string(), channels, (int)lookahead, head_pad, head_pad + lookahead,
           source, frames, dtx, head_pad + lookahead + source,
           (head_pad + lookahead + source + 47) / 48, bytes);
    free(pcm);
    opus_encoder_destroy(enc);
    return 0;
}
