/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * bench_condition: the benchmark's one conditioning step.
 *
 * Decode the source, resample to 48 kHz with libsoxr, normalize toward
 * the profile's target under its capped rule, and write 16-bit PCM. Every
 * codec in the benchmark is then given this file and nothing else, so
 * they all start from bit-identical input, and that input is also the
 * reference a quality metric would compare against.
 *
 * Several inputs are joined end to end into one program: a book that
 * arrives as a few hundred tracks is one title. Nothing is held in
 * memory but one block, so an 11-hour book is no harder than a minute.
 * The source is read three times: once to see whether its two channels
 * are the same signal, once to measure, once to write.
 *
 * 16 bits because that is the one sample format every encoder here takes
 * natively: libfdk-aac's input is 16-bit. Samples are rounded, with no
 * dither: after normalization the peak is at or under -1 dBTP.
 *
 * usage: bench_condition [--fold-identical] <out.wav> <in>...
 *   --fold-identical  write mono if every input's two channels are sample
 *                     for sample the same
 *
 * Prints one JSON object describing the source and what was done,
 * including where each input begins in the output, in samples.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ebur128.h>
#include <sndfile.h>
#include <soxr.h>

#define RATE 48000
#define BLOCK 65536
#define TARGET_STEREO (-18.0) /* tools/profile_v0.h */
#define TARGET_MONO (-21.0)
#define CEILING (-1.0)

typedef struct reader {
    char **paths;
    int n_paths, next;
    SNDFILE *sf;
    int src_channels, out_channels, rate;
    float pair[BLOCK * 2];
} reader;

static void reader_start(reader *r)
{
    if (r->sf != NULL) {
        sf_close(r->sf);
    }
    r->sf = NULL;
    r->next = 0;
}

/* The next block of the joined source, in the output's channel layout.
 * Returns frames read, 0 at the end, -1 on error. */
static long reader_read(reader *r, float *dst)
{
    for (;;) {
        sf_count_t got;
        long i;

        if (r->sf == NULL) {
            SF_INFO info;
            if (r->next == r->n_paths) {
                return 0;
            }
            memset(&info, 0, sizeof info);
            r->sf = sf_open(r->paths[r->next++], SFM_READ, &info);
            if (r->sf == NULL || info.channels != r->src_channels || info.samplerate != r->rate) {
                fprintf(stderr, "bench_condition: %s cannot be read, or differs in rate or "
                                "channels from the first input\n", r->paths[r->next - 1]);
                return -1;
            }
        }
        got = sf_readf_float(r->sf, r->src_channels == 2 ? r->pair : dst, BLOCK);
        if (got <= 0) {
            sf_close(r->sf);
            r->sf = NULL;
            continue;
        }
        if (r->src_channels == 2) {
            for (i = 0; i < got; i++) {
                if (r->out_channels == 1) {
                    dst[i] = r->pair[2 * i];
                } else {
                    dst[2 * i] = r->pair[2 * i];
                    dst[2 * i + 1] = r->pair[2 * i + 1];
                }
            }
        }
        return (long)got;
    }
}

/*
 * Run the whole joined source through the resampler and hand each block
 * of 48 kHz output to `sink`. The output is exactly n48 frames: trimmed
 * to that, or padded with zeros up to it (A.13).
 */
typedef int (*sink_fn)(void *ctx, const float *frames, size_t n);

static int resampled(reader *r, int64_t n48, sink_fn sink, void *ctx)
{
    static float in[BLOCK * 2], out[BLOCK * 2];
    const size_t ch = (size_t)r->out_channels;
    soxr_t rs = NULL;
    int64_t produced = 0;
    int eof = 0, ok = 1;

    reader_start(r);
    if (r->rate != RATE) {
        soxr_error_t err = NULL;
        const soxr_io_spec_t io = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
        const soxr_quality_spec_t q = soxr_quality_spec(SOXR_VHQ, 0);
        const soxr_runtime_spec_t rt = soxr_runtime_spec(1);
        rs = soxr_create(r->rate, RATE, (unsigned)ch, &err, &io, &q, &rt);
        if (rs == NULL) {
            return 0;
        }
    }
    while (ok && produced < n48) {
        long got = eof ? 0 : reader_read(r, in);
        size_t idone = 0, odone = 0, pos = 0;

        if (got < 0) {
            ok = 0;
            break;
        }
        eof = got == 0;
        if (rs == NULL) {
            if (eof) {
                memset(out, 0, sizeof out);
                odone = BLOCK;
            } else {
                memcpy(out, in, (size_t)got * ch * sizeof *in);
                odone = (size_t)got;
            }
            if ((int64_t)odone > n48 - produced) {
                odone = (size_t)(n48 - produced);
            }
            ok = sink(ctx, out, odone);
            produced += (int64_t)odone;
            continue;
        }
        /* Feed the block, taking output until the resampler wants more. */
        do {
            if (soxr_process(rs, eof ? NULL : in + pos * ch, eof ? 0 : (size_t)got - pos, &idone,
                             out, BLOCK, &odone) != NULL) {
                ok = 0;
                break;
            }
            pos += idone;
            if (eof && odone == 0) {
                /* Drained short of n48: the rest is silence. */
                memset(out, 0, sizeof out);
                odone = BLOCK;
            }
            if ((int64_t)odone > n48 - produced) {
                odone = (size_t)(n48 - produced);
            }
            ok = sink(ctx, out, odone);
            produced += (int64_t)odone;
        } while (ok && produced < n48 && (eof || pos < (size_t)got || odone > 0));
    }
    if (rs != NULL) {
        soxr_delete(rs);
    }
    return ok;
}

static int measure_sink(void *ctx, const float *frames, size_t n)
{
    return n == 0 || ebur128_add_frames_float(ctx, frames, n) == EBUR128_SUCCESS;
}

typedef struct writer {
    SNDFILE *out;
    double gain;
    int channels;
    uint64_t clipped;
    short pcm[BLOCK * 2];
} writer;

static int write_sink(void *ctx, const float *frames, size_t n)
{
    writer *w = ctx;
    size_t k;
    for (k = 0; k < n * (size_t)w->channels; k++) {
        double v = floor((double)frames[k] * w->gain * 32768.0 + 0.5);
        if (v > 32767) {
            v = 32767;
            w->clipped++;
        } else if (v < -32768) {
            v = -32768;
            w->clipped++;
        }
        w->pcm[k] = (short)v;
    }
    return n == 0 || sf_writef_short(w->out, w->pcm, (sf_count_t)n) == (sf_count_t)n;
}

int main(int argc, char **argv)
{
    static reader r;
    static writer w;
    static float block[BLOCK * 2];
    int fold = 0, identical = 0, c, i;
    int64_t n_src = 0, n48, *starts;
    double i_lufs = 0, peak = 0, gain_db, wanted, target;
    ebur128_state *st;
    SF_INFO info;
    const char *out_path;

    if (argc > 1 && strcmp(argv[1], "--fold-identical") == 0) {
        fold = 1;
        argv++;
        argc--;
    }
    if (argc < 3) {
        fputs("usage: bench_condition [--fold-identical] <out.wav> <in>...\n", stderr);
        return 3;
    }
    out_path = argv[1];
    r.paths = argv + 2;
    r.n_paths = argc - 2;
    starts = calloc((size_t)r.n_paths + 1, sizeof *starts);

    /* Pass 0: lengths, and whether the channels are one signal. */
    memset(&info, 0, sizeof info);
    r.sf = sf_open(r.paths[0], SFM_READ, &info);
    if (r.sf == NULL || info.channels < 1 || info.channels > 2 || starts == NULL) {
        fprintf(stderr, "bench_condition: cannot use %s\n", r.paths[0]);
        return 3;
    }
    r.src_channels = r.out_channels = info.channels;
    r.rate = info.samplerate;
    identical = info.channels == 2;
    reader_start(&r);
    for (i = 0; i < r.n_paths; i++) {
        sf_count_t got;
        SNDFILE *f;
        memset(&info, 0, sizeof info);
        f = sf_open(r.paths[i], SFM_READ, &info);
        if (f == NULL || info.channels != r.src_channels || info.samplerate != r.rate) {
            fprintf(stderr, "bench_condition: %s cannot be read, or differs in rate or "
                            "channels from the first input\n", r.paths[i]);
            return 3;
        }
        starts[i] = n_src;
        while ((got = sf_readf_float(f, block, BLOCK)) > 0) {
            sf_count_t k;
            n_src += got;
            for (k = 0; identical && k < got; k++) {
                identical = block[2 * k] == block[2 * k + 1];
            }
        }
        sf_close(f);
    }
    starts[r.n_paths] = n_src;
    if (n_src <= 0) {
        return 3;
    }
    if (fold && identical) {
        r.out_channels = 1;
    }
    /* A.13: exactly ceil(n x 48000 / r) samples. */
    n48 = (n_src * RATE + r.rate - 1) / r.rate;

    /* Pass 1: measure the 48 kHz program. */
    st = ebur128_init((unsigned)r.out_channels, RATE, EBUR128_MODE_I | EBUR128_MODE_TRUE_PEAK);
    if (st == NULL || !resampled(&r, n48, measure_sink, st) ||
        ebur128_loudness_global(st, &i_lufs) != EBUR128_SUCCESS) {
        fputs("bench_condition: measuring failed\n", stderr);
        return 3;
    }
    for (c = 0; c < r.out_channels; c++) {
        double v = 0;
        ebur128_true_peak(st, (unsigned)c, &v);
        peak = v > peak ? v : peak;
    }
    ebur128_destroy(&st);
    target = r.out_channels == 1 ? TARGET_MONO : TARGET_STEREO;
    wanted = target - i_lufs;
    gain_db = wanted;
    if (CEILING - 20 * log10(peak) < gain_db) {
        gain_db = CEILING - 20 * log10(peak);
    }

    /* Pass 2: write. */
    memset(&info, 0, sizeof info);
    info.samplerate = RATE;
    info.channels = r.out_channels;
    info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
    if ((uint64_t)n48 * (uint64_t)r.out_channels * 2u > 0xFFFFF000u) {
        fputs("bench_condition: the conditioned program would not fit a WAV file\n", stderr);
        return 3;
    }
    w.out = sf_open(out_path, SFM_WRITE, &info);
    w.gain = pow(10.0, gain_db / 20.0);
    w.channels = r.out_channels;
    if (w.out == NULL || !resampled(&r, n48, write_sink, &w) || sf_close(w.out) != 0) {
        fprintf(stderr, "bench_condition: cannot write %s\n", out_path);
        return 3;
    }

    printf("{\"source_rate\":%d,\"source_channels\":%d,\"source_frames\":%lld,"
           "\"identical_channels\":%s,\"channels\":%d,\"frames_48k\":%lld,"
           "\"resampler\":\"%s\",\"i_lufs\":%.3f,\"tp_dbfs\":%.3f,\"target_lufs\":%.1f,"
           "\"gain_db\":%.3f,\"shortfall_db\":%.3f,\"clipped\":%llu,"
           "\"libsoxr\":\"%s\",\"libsndfile\":\"%s\",\"input_starts_48k\":[",
           r.rate, r.src_channels, (long long)n_src, identical ? "true" : "false",
           r.out_channels, (long long)n48, r.rate == RATE ? "none" : "SOXR_VHQ", i_lufs,
           20 * log10(peak), target, gain_db, wanted - gain_db, (unsigned long long)w.clipped,
           soxr_version(), sf_version_string());
    for (i = 0; i < r.n_paths; i++) {
        /* Where input i begins in the output, to the nearest sample. */
        printf("%s%lld", i ? "," : "", (long long)((starts[i] * RATE + r.rate / 2) / r.rate));
    }
    printf("]}\n");
    free(starts);
    return 0;
}
