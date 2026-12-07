/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacenc: FLAC or WAV and a JSON manifest in, LFAC out.
 *
 * The source is read twice and never held in
 * memory, so a ten-hour program costs a few megabytes of per-frame notes:
 *
 *   pass 1  resample to 48 kHz, measure loudness (BS.1770, libebur128),
 *           note each 20 ms frame's energy and zero-crossing rate, and
 *           classify segments from those notes.
 *   between choose the gain, find the pauses, decide the resets.
 *   pass 2  resample again, apply the gain, encode, and decode each packet
 *           as it is made so the stored loudness is that of the output.
 *
 * The result is written as a packaging input (docs/packaging-input.md)
 * and handed to the liblfac writer through the same loader lfacpack uses.
 * lfacenc never lays out a byte of the container itself.
 *
 * Transcript and sync data come from the manifest already aligned. This
 * tool shifts their times, cuts them into one chunk per chapter, and
 * compresses each chunk. It does no alignment of its own.
 *
 * The manifest is one JSON object. It is this tool's own interface and
 * not part of the format:
 *
 *   manifest_version  1
 *   audio             path to a FLAC or WAV file, 1 or 2 channels
 *   meta              the META values of A.5, as docs/packaging-input.md
 *                     writes them. Not loudness (measured) and not
 *                     cover_thumb (below)
 *   cover_thumb       path to a JPEG of at most 32 KiB. Optional
 *   cover             path to the full-resolution JPEG. Optional
 *   chapters          array of { start, title, depth }. start is in
 *                     milliseconds of source time
 *   transcript        { granularity: "sentence" or "word",
 *                       spans: [ { start, dur, text, words } ] }
 *                     words, at word granularity only, is an array of
 *                     { start, off, len }: a time, and a byte range into
 *                     the span's UTF-8 text
 *   sync              array of editions: { edition_id, locator_scheme,
 *                     anchor_granularity, content_hash, anchors }
 *                     an anchor is { audio, locator }, or { audio, kind:
 *                     "audio_only" }, or { locator, kind: "text_only" }.
 *                     locator_hex replaces locator for a scheme whose
 *                     locators are not text
 *
 * Every time is in milliseconds of source time. Spans and anchors must be
 * in time order.
 *
 * Paths are relative to the manifest's directory. An unknown key is an
 * error.
 *
 * Exit status: 0 written, 2 the manifest or the packaging input was
 * rejected, 3 usage or I/O error.
 */
#define _POSIX_C_SOURCE 200809L /* mkdir, getpid, rmdir */

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ebur128.h>
#include <opus.h>
#include <sndfile.h>
#include <soxr.h>

#include "json.h"
#include "lfac/lfac_text.h"
#include "pkginput.h"
#include "profile_v0.h"

#define EXIT_REJECTED 2
#define EXIT_USAGE 3

#define RATE 48000
#define FRAME 960 /* 20 ms at 48 kHz: the only frame size A.10 allows */
#define MAX_PACKET 4000
#define CHUNK 4096 /* source frames read at a time */

static void say(const char *fmt, ...)
{
    va_list ap;
    fputs("lfacenc: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ---- The source, as 48 kHz float -------------------------------------- */

typedef struct source {
    SNDFILE *sf;
    SF_INFO info;
    soxr_t rs; /* NULL when the source is already at 48 kHz */
    int channels;     /* of the program: 1 for a two-channel source that is not truly stereo */
    int fold;         /* the source's two channels are identical: keep one */
    float *pair;      /* scratch for reading two channels when folding */
    int64_t n_src;    /* n: frames in the file */
    int64_t n48;      /* ceil(n x 48000 / r) (A.13) */
    int64_t produced; /* frames handed out since the last rewind */
    float *in;
    size_t in_len, in_pos;
    int eof, drained;
} source;

/* fold_identical: treat a two-channel source whose channels are the same
 * as mono. For encoding. A meter measures what it is given. */
static int src_open(source *s, const char *path, int fold_identical)
{
    memset(s, 0, sizeof *s);
    s->sf = sf_open(path, SFM_READ, &s->info);
    if (s->sf == NULL) {
        say("cannot read %s: %s", path, sf_strerror(NULL));
        return 0;
    }
    s->channels = s->info.channels;
    s->n_src = (int64_t)s->info.frames;
    s->pair = malloc((size_t)CHUNK * 2 * sizeof *s->pair);
    if (s->pair == NULL) {
        say("out of memory");
        return 0;
    }
    /* Section 8, Q1: the file is mono unless the source is truly stereo.
     * A two-channel source whose channels are sample for sample the same
     * is a mono program in a stereo wrapper, and is treated as mono. Only
     * exact identity counts: anything less is a judgement about content,
     * which this tool does not make. */
    if (fold_identical && s->info.channels == 2 && s->info.seekable) {
        sf_count_t got;
        int same = 1;
        while (same && (got = sf_readf_float(s->sf, s->pair, CHUNK)) > 0) {
            sf_count_t i;
            for (i = 0; i < got && same; i++) {
                same = s->pair[2 * i] == s->pair[2 * i + 1];
            }
        }
        if (sf_seek(s->sf, 0, SEEK_SET) != 0) {
            say("cannot rewind the source");
            return 0;
        }
        if (same) {
            s->fold = 1;
            s->channels = 1;
        }
    }
    if (s->n_src <= 0 || s->info.samplerate <= 0 || !s->info.seekable) {
        say("%s does not state its length, or cannot be read twice", path);
        return 0;
    }
    if (s->n_src > INT64_MAX / RATE) {
        say("%s is too long", path);
        return 0;
    }
    s->n48 = (s->n_src * RATE + s->info.samplerate - 1) / s->info.samplerate;
    /* A float source may hold values past full scale. Leave them alone:
     * the normalization stage is what deals with level. */
    sf_command(s->sf, SFC_SET_CLIPPING, NULL, SF_FALSE);
    if (s->info.samplerate != RATE) {
        soxr_error_t err = NULL;
        const soxr_io_spec_t io = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
        const soxr_quality_spec_t q = soxr_quality_spec(PROFILE_SOXR_RECIPE, 0);
        /* One thread: the output must not depend on the machine. */
        const soxr_runtime_spec_t rt = soxr_runtime_spec(1);
        s->rs = soxr_create((double)s->info.samplerate, (double)RATE, (unsigned)s->channels,
                            &err, &io, &q, &rt);
        if (s->rs == NULL || err != NULL) {
            say("resampler: %s", err ? soxr_strerror(err) : "cannot be created");
            return 0;
        }
        s->in = malloc((size_t)CHUNK * (size_t)s->channels * sizeof *s->in);
        if (s->in == NULL) {
            say("out of memory");
            return 0;
        }
    }
    return 1;
}

/* Read source frames in the program's channel layout. */
static sf_count_t src_frames(source *s, float *dst, sf_count_t want)
{
    sf_count_t got = 0;

    if (!s->fold) {
        return sf_readf_float(s->sf, dst, want);
    }
    while (got < want) {
        const sf_count_t ask = want - got < CHUNK ? want - got : CHUNK;
        const sf_count_t n = sf_readf_float(s->sf, s->pair, ask);
        sf_count_t i;
        if (n <= 0) {
            break;
        }
        for (i = 0; i < n; i++) {
            dst[got + i] = s->pair[2 * i];
        }
        got += n;
    }
    return got;
}

static int src_rewind(source *s)
{
    if (sf_seek(s->sf, 0, SEEK_SET) != 0) {
        say("cannot rewind the source");
        return 0;
    }
    if (s->rs != NULL) {
        soxr_clear(s->rs);
    }
    s->produced = 0;
    s->in_len = s->in_pos = 0;
    s->eof = s->drained = 0;
    return 1;
}

/*
 * The next `want` frames of the 48 kHz program. The program is exactly
 * n48 frames long: what the resampler produces is trimmed to that, or
 * padded with zeros up to it (A.13). Returns the number of frames
 * written, which is less than `want` only at the end of the program, or
 * -1 on a resampler failure.
 */
static long src_read(source *s, float *out, long want)
{
    long got = 0;
    const size_t ch = (size_t)s->channels;

    while (got < want && s->produced < s->n48) {
        long room = want - got, r;
        float *dst = out + (size_t)got * ch;

        if ((int64_t)room > s->n48 - s->produced) {
            room = (long)(s->n48 - s->produced);
        }
        if (s->rs == NULL) {
            r = (long)src_frames(s, dst, room);
            if (r <= 0) {
                memset(dst, 0, (size_t)room * ch * sizeof *dst);
                r = room;
            }
        } else if (s->drained) {
            memset(dst, 0, (size_t)room * ch * sizeof *dst);
            r = room;
        } else {
            size_t idone = 0, odone = 0;
            soxr_error_t err;
            int flushing;

            if (s->in_pos == s->in_len && !s->eof) {
                const sf_count_t n = src_frames(s, s->in, CHUNK);
                s->in_pos = 0;
                s->in_len = n > 0 ? (size_t)n : 0;
                s->eof = n <= 0;
            }
            flushing = s->eof && s->in_pos == s->in_len;
            err = soxr_process(s->rs, flushing ? NULL : s->in + s->in_pos * ch,
                               s->in_len - s->in_pos, &idone, dst, (size_t)room, &odone);
            if (err != NULL) {
                say("resampler: %s", soxr_strerror(err));
                return -1;
            }
            s->in_pos += idone;
            if (flushing && odone == 0) {
                s->drained = 1;
            }
            r = (long)odone;
        }
        got += r;
        s->produced += r;
    }
    return got;
}

static void src_close(source *s)
{
    if (s->rs != NULL) {
        soxr_delete(s->rs);
    }
    if (s->sf != NULL) {
        sf_close(s->sf);
    }
    free(s->in);
    free(s->pair);
}

/* ---- Loudness ----------------------------------------------------------- */

typedef struct loudness {
    int valid; /* 0 when the program is silent: there is nothing to state */
    double i_lufs, lra, tp_dbfs;
} loudness;

static ebur128_state *meter_new(int channels)
{
    ebur128_state *st = ebur128_init((unsigned)channels, RATE,
                                     EBUR128_MODE_I | EBUR128_MODE_LRA | EBUR128_MODE_TRUE_PEAK);
    if (st == NULL) {
        return NULL;
    }
    /* BS.1770 channel weights. One and two channels need nothing beyond
     * the library's defaults: a mono program is measured as one channel.
     * The wider layouts are only reached by --measure. */
    if (channels == 5 || channels == 6) {
        int c = 0;
        ebur128_set_channel(st, (unsigned)c++, EBUR128_LEFT);
        ebur128_set_channel(st, (unsigned)c++, EBUR128_RIGHT);
        ebur128_set_channel(st, (unsigned)c++, EBUR128_CENTER);
        if (channels == 6) {
            ebur128_set_channel(st, (unsigned)c++, EBUR128_UNUSED); /* LFE */
        }
        ebur128_set_channel(st, (unsigned)c++, EBUR128_LEFT_SURROUND);
        ebur128_set_channel(st, (unsigned)c++, EBUR128_RIGHT_SURROUND);
    }
    return st;
}

static int meter_read(ebur128_state *st, int channels, loudness *out)
{
    double peak = 0, v;
    int c;

    if (ebur128_loudness_global(st, &out->i_lufs) != EBUR128_SUCCESS ||
        ebur128_loudness_range(st, &out->lra) != EBUR128_SUCCESS) {
        return 0;
    }
    for (c = 0; c < channels; c++) {
        if (ebur128_true_peak(st, (unsigned)c, &v) != EBUR128_SUCCESS) {
            return 0;
        }
        peak = v > peak ? v : peak;
    }
    out->tp_dbfs = peak > 0 ? 20.0 * log10(peak) : -HUGE_VAL;
    out->valid = isfinite(out->i_lufs) && isfinite(out->tp_dbfs) && isfinite(out->lra);
    return 1;
}

/* ---- Pass 1 ------------------------------------------------------------- */

typedef struct analysis {
    int64_t frames;        /* 20 ms frames of the program, the last one zero-padded */
    double *energy;        /* mean square of each frame, over all channels */
    float *zcr;            /* zero crossings per sample, of the channel sum */
    int64_t windows;
    unsigned char *cls;    /* one profile_class per window */
    int64_t class_windows[CLASS_COUNT];
    loudness source;
} analysis;

static int analyze(source *s, analysis *a)
{
    const size_t ch = (size_t)s->channels;
    float *buf = malloc((size_t)FRAME * ch * sizeof *buf);
    ebur128_state *st = meter_new(s->channels);
    double prev = 0;
    int64_t f;
    int ok = 0;

    memset(a, 0, sizeof *a);
    a->frames = (s->n48 + FRAME - 1) / FRAME;
    a->energy = calloc((size_t)a->frames, sizeof *a->energy);
    a->zcr = calloc((size_t)a->frames, sizeof *a->zcr);
    if (buf == NULL || st == NULL || a->energy == NULL || a->zcr == NULL) {
        say("out of memory");
        goto done;
    }
    for (f = 0; f < a->frames; f++) {
        const long n = src_read(s, buf, FRAME);
        double sum = 0;
        long i, crossings = 0;
        size_t c;

        if (n < 0) {
            goto done;
        }
        if (ebur128_add_frames_float(st, buf, (size_t)n) != EBUR128_SUCCESS) {
            say("loudness meter failed");
            goto done;
        }
        for (i = 0; i < n; i++) {
            double mix = 0;
            for (c = 0; c < ch; c++) {
                const double v = buf[(size_t)i * ch + c];
                sum += v * v;
                mix += v;
            }
            crossings += (mix < 0) != (prev < 0);
            prev = mix;
        }
        /* The frame is 960 samples on the lattice whatever n is: beyond
         * the end of the program counts as silence. */
        a->energy[f] = sum / (double)(FRAME * ch);
        a->zcr[f] = (float)crossings / FRAME;
    }
    ok = meter_read(st, s->channels, &a->source);
    if (!ok) {
        say("loudness meter failed");
    }
done:
    if (st != NULL) {
        ebur128_destroy(&st);
    }
    free(buf);
    return ok;
}

/* The heuristic is described where its constants are, in profile_v0.h. */
static int classify(analysis *a)
{
    const double active = pow(10.0, CLASSIFY_ACTIVE_DBFS / 10.0);
    unsigned char *raw;
    int64_t w, first_known = -1;
    int cur, pend = -1, pend_n = 0;

    a->windows = (a->frames + CLASSIFY_WINDOW_FRAMES - 1) / CLASSIFY_WINDOW_FRAMES;
    raw = malloc((size_t)a->windows);
    a->cls = malloc((size_t)a->windows);
    if (raw == NULL || a->cls == NULL) {
        free(raw);
        say("out of memory");
        return 0;
    }
    for (w = 0; w < a->windows; w++) {
        const int64_t lo = w * CLASSIFY_WINDOW_FRAMES;
        const int64_t hi = lo + CLASSIFY_WINDOW_FRAMES < a->frames ? lo + CLASSIFY_WINDOW_FRAMES
                                                                    : a->frames;
        double mean_e = 0, mean_z = 0;
        int n_active = 0, low = 0, high = 0, speechy;
        int64_t f;

        for (f = lo; f < hi; f++) {
            mean_e += a->energy[f];
            mean_z += a->zcr[f];
            n_active += a->energy[f] > active;
        }
        mean_e /= (double)(hi - lo);
        mean_z /= (double)(hi - lo);
        if (n_active < CLASSIFY_MIN_ACTIVE) {
            raw[w] = 255; /* too little signal to judge */
            continue;
        }
        for (f = lo; f < hi; f++) {
            low += a->energy[f] < CLASSIFY_LOW_ENERGY * mean_e;
            high += a->zcr[f] > CLASSIFY_HIGH_ZCR * mean_z;
        }
        speechy = ((double)low / (double)(hi - lo) >= CLASSIFY_DYNAMICS_MIN) +
                  ((double)high / (double)(hi - lo) >= CLASSIFY_CROSSINGS_MIN);
        raw[w] = (unsigned char)(speechy == 2 ? CLASS_NARRATION
                                              : speechy == 1 ? CLASS_MIXED : CLASS_MUSIC);
        if (first_known < 0) {
            first_known = w;
        }
    }
    /* A window with nothing to judge takes the class before it, and the
     * ones before any judgement take the first. A program with no
     * judgement at all is called narration: it is the cheapest class, and
     * there is nothing to encode. */
    cur = first_known < 0 ? CLASS_NARRATION : raw[first_known];
    for (w = 0; w < a->windows; w++) {
        if (raw[w] == 255) {
            raw[w] = (unsigned char)cur;
        }
        cur = raw[w];
    }
    cur = raw[0];
    for (w = 0; w < a->windows; w++) {
        if (raw[w] == cur) {
            pend_n = 0;
        } else if (raw[w] == pend && pend_n > 0) {
            pend_n++;
        } else {
            pend = raw[w];
            pend_n = 1;
        }
        a->cls[w] = (unsigned char)cur;
        if (pend_n >= CLASSIFY_HOLD_WINDOWS) {
            /* The new class holds. It began where its run began. */
            int64_t back;
            cur = pend;
            for (back = 0; back < pend_n; back++) {
                a->cls[w - back] = (unsigned char)cur;
            }
            pend_n = 0;
        }
    }
    for (w = 0; w < a->windows; w++) {
        a->class_windows[a->cls[w]]++;
    }
    free(raw);
    return 1;
}

static void analysis_free(analysis *a)
{
    free(a->energy);
    free(a->zcr);
    free(a->cls);
}

/* ---- The manifest ------------------------------------------------------- */

typedef struct chapter {
    uint64_t source_ms, media_ms;
    uint64_t depth;
    const json_value *title;
    /* Filled in for the report. */
    int64_t packet;
    int in_pause, reset;
} chapter;

typedef struct manifest {
    arena a;
    char *dir; /* where relative paths start */
    const json_value *root, *meta;
    char *audio, *thumb, *cover;
    chapter *chapters;
    size_t n_chapters;
    int per_chapter_keys;
    const json_value *transcript, *sync; /* NULL when absent */
    int elect_trsc, elect_sync;
} manifest;

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data = NULL;
    long n;

    if (f != NULL && fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0) {
        rewind(f);
        data = malloc((size_t)n + 1);
        if (data != NULL && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
        *len = (size_t)n;
    }
    if (f != NULL) {
        fclose(f);
    }
    return data;
}

static int bad(const char *fmt, ...)
{
    va_list ap;
    fputs("rejected: manifest: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return EXIT_REJECTED;
}

/* A path from the manifest, made relative to the manifest's directory.
 * NULL when the key is absent. *rc is set when it is present and wrong. */
static char *manifest_path(manifest *m, const char *key, int *rc)
{
    const json_value *v = json_get(m->root, key);
    char *out;
    size_t dl;

    if (v == NULL) {
        return NULL;
    }
    if (v->type != JSON_STRING || v->str_len == 0 || memchr(v->str, 0, v->str_len) != NULL) {
        *rc = bad("%s must be a path", key);
        return NULL;
    }
    dl = strlen(m->dir);
    out = arena_alloc(&m->a, dl + v->str_len + 2);
    if (out == NULL) {
        *rc = EXIT_USAGE;
        return NULL;
    }
    if (v->str[0] == '/') {
        memcpy(out, v->str, v->str_len);
    } else {
        memcpy(out, m->dir, dl);
        out[dl] = '/';
        memcpy(out + dl + 1, v->str, v->str_len);
    }
    return out;
}

/* Returns 0, or the exit status to stop with. */
static int manifest_load(manifest *m, const char *path)
{
    static const char *const known[] = {"manifest_version", "audio", "meta", "cover_thumb",
                                        "cover", "chapters", "transcript", "sync"};
    const char *err = NULL, *slash = strrchr(path, '/');
    const json_value *v, *list;
    uint8_t *text;
    size_t len = 0, i, k;
    int rc = 0;

    memset(m, 0, sizeof *m);
    text = read_file(path, &len);
    if (text == NULL) {
        say("cannot read %s", path);
        return EXIT_USAGE;
    }
    m->dir = arena_alloc(&m->a, strlen(path) + 2);
    if (m->dir == NULL) {
        free(text);
        return EXIT_USAGE;
    }
    if (slash == NULL) {
        strcpy(m->dir, ".");
    } else {
        memcpy(m->dir, path, (size_t)(slash - path));
    }
    m->root = json_parse(&m->a, text, len, &err);
    free(text);
    if (m->root == NULL) {
        return bad("%s", err ? err : "not JSON");
    }
    if (m->root->type != JSON_OBJECT) {
        return bad("the top level must be an object");
    }
    for (i = 0; i < m->root->count; i++) {
        const json_value *key = m->root->keys[i];
        for (k = 0; k < sizeof known / sizeof known[0]; k++) {
            if (key->str_len == strlen(known[k]) && memcmp(key->str, known[k], key->str_len) == 0) {
                break;
            }
        }
        if (k == sizeof known / sizeof known[0]) {
            return bad("unknown key \"%.*s\"", (int)key->str_len, (const char *)key->str);
        }
    }
    v = json_get(m->root, "manifest_version");
    if (v == NULL || v->type != JSON_INT || v->negative || v->magnitude != 1) {
        return bad("manifest_version must be 1");
    }
    m->transcript = json_get(m->root, "transcript");
    m->sync = json_get(m->root, "sync");
    if (m->sync != NULL && m->sync->type != JSON_ARRAY) {
        return bad("sync must be an array of editions");
    }
    if (m->sync != NULL && m->sync->count == 0) {
        m->sync = NULL; /* no editions means no SYNC section */
    }

    m->audio = manifest_path(m, "audio", &rc);
    if (rc == 0 && m->audio == NULL) {
        return bad("audio is required");
    }
    m->thumb = manifest_path(m, "cover_thumb", &rc);
    m->cover = manifest_path(m, "cover", &rc);
    if (rc != 0) {
        return rc;
    }

    /* META values are passed through as written and judged where every
     * packaging input is judged. Two keys are not the manifest's to give. */
    m->meta = json_get(m->root, "meta");
    if (m->meta != NULL) {
        if (m->meta->type != JSON_OBJECT) {
            return bad("meta must be an object");
        }
        for (i = 0; i < m->meta->count; i++) {
            const json_value *key = m->meta->keys[i];
            if ((key->str_len == 8 && memcmp(key->str, "loudness", 8) == 0) ||
                (key->str_len == 11 && memcmp(key->str, "cover_thumb", 11) == 0)) {
                return bad("meta.%.*s is not given: loudness is measured, and the thumbnail "
                           "is the top-level cover_thumb",
                           (int)key->str_len, (const char *)key->str);
            }
        }
    }

    list = json_get(m->root, "chapters");
    if (list == NULL || list->type != JSON_ARRAY || list->count == 0) {
        return bad("chapters must be an array of at least one chapter");
    }
    m->n_chapters = list->count;
    m->chapters = arena_alloc(&m->a, list->count * sizeof *m->chapters);
    if (m->chapters == NULL) {
        return EXIT_USAGE;
    }
    for (i = 0; i < list->count; i++) {
        const json_value *c = list->items[i], *start, *depth;
        if (c->type != JSON_OBJECT || c->count != 3) {
            return bad("chapter %zu must have exactly start, title and depth", i);
        }
        start = json_get(c, "start");
        depth = json_get(c, "depth");
        m->chapters[i].title = json_get(c, "title");
        if (start == NULL || start->type != JSON_INT || start->negative || start->overflow ||
            start->magnitude > UINT64_MAX / 2) {
            return bad("chapter %zu: start must be a time in milliseconds", i);
        }
        if (depth == NULL || depth->type != JSON_INT || depth->negative || depth->overflow) {
            return bad("chapter %zu: depth must be an integer", i);
        }
        if (m->chapters[i].title == NULL || m->chapters[i].title->type != JSON_STRING) {
            return bad("chapter %zu: title must be a string", i);
        }
        m->chapters[i].source_ms = start->magnitude;
        m->chapters[i].depth = depth->magnitude;
    }
    return 0;
}

/* ---- Writing JSON ------------------------------------------------------- */

static void put_string(FILE *f, const uint8_t *s, size_t n)
{
    size_t i;
    fputc('"', f);
    for (i = 0; i < n; i++) {
        const unsigned c = s[i];
        if (c == '"' || c == '\\') {
            fprintf(f, "\\%c", (int)c);
        } else if (c < 0x20) {
            fprintf(f, "\\u%04x", c);
        } else {
            fputc((int)c, f);
        }
    }
    fputc('"', f);
}

/* A float, with enough digits to round-trip and always in a form JSON
 * readers take for a float (docs/packaging-input.md, Conventions). */
static void put_float(FILE *f, double v)
{
    char buf[40];
    snprintf(buf, sizeof buf, "%.17g", v);
    fputs(buf, f);
    if (strpbrk(buf, ".eE") == NULL) {
        fputs(".0", f);
    }
}

static void put_value(FILE *f, const json_value *v)
{
    size_t i;
    switch (v->type) {
    case JSON_NULL:
        fputs("null", f);
        break;
    case JSON_BOOL:
        fputs(v->boolean ? "true" : "false", f);
        break;
    case JSON_INT:
        if (v->overflow) {
            put_float(f, v->number);
        } else {
            fprintf(f, "%s%llu", v->negative && v->magnitude ? "-" : "",
                    (unsigned long long)v->magnitude);
        }
        break;
    case JSON_FLOAT:
        put_float(f, v->number);
        break;
    case JSON_STRING:
        put_string(f, v->str, v->str_len);
        break;
    case JSON_ARRAY:
        fputc('[', f);
        for (i = 0; i < v->count; i++) {
            fputs(i ? "," : "", f);
            put_value(f, v->items[i]);
        }
        fputc(']', f);
        break;
    case JSON_OBJECT:
        fputc('{', f);
        for (i = 0; i < v->count; i++) {
            fputs(i ? "," : "", f);
            put_string(f, v->keys[i]->str, v->keys[i]->str_len);
            fputc(':', f);
            put_value(f, v->items[i]);
        }
        fputc('}', f);
        break;
    }
}

/* ---- The plan between the passes --------------------------------------- */

typedef struct pause_entry {
    uint32_t start_ms, dur_ms;
} pause_entry;

typedef struct plan {
    int channels;
    int application;
    opus_int32 lookahead;
    int64_t head_pad, pre_skip;
    int64_t total_samples, n_records, duration_ms;
    double target_lufs;        /* by channel count: see profile_v0.h */
    double gain_db, wanted_db; /* applied, and what the target alone asked for */
    int normalize;
    unsigned char *silent; /* one flag per record, in media time */
    double floor_dbfs, threshold_dbfs;
    pause_entry *pauses;
    uint32_t n_pauses;
    unsigned min_pause_ms;
} plan;

static int cmp_double(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/*
 * Pause detection. Frames are 20 ms on the packet lattice
 * in media time. pre_skip is a whole number of records, so the frames
 * pass 1 measured from the first program sample are that same lattice,
 * pre_skip / 960 records later. Everything before the program is silence.
 */
static int find_pauses(const analysis *a, plan *p)
{
    const int64_t lead = p->pre_skip / FRAME;
    const double g2 = pow(10.0, p->gain_db / 10.0);
    double *sorted = malloc((size_t)p->n_records * sizeof *sorted);
    double floor_e, threshold;
    int64_t s, rank, run = 0;
    uint32_t cap = 0;

    p->silent = malloc((size_t)p->n_records);
    if (sorted == NULL || p->silent == NULL) {
        free(sorted);
        say("out of memory");
        return 0;
    }
    for (s = 0; s < p->n_records; s++) {
        sorted[s] = s < lead ? 0.0 : a->energy[s - lead] * g2;
    }
    qsort(sorted, (size_t)p->n_records, sizeof *sorted, cmp_double);
    rank = (p->n_records * PAUSE_FLOOR_PERCENTILE + 99) / 100; /* nearest rank */
    floor_e = sorted[rank > 0 ? rank - 1 : 0];
    free(sorted);

    threshold = pow(10.0, PAUSE_ABS_DBFS / 10.0);
    if (floor_e * pow(10.0, PAUSE_FLOOR_MARGIN_DB / 10.0) > threshold) {
        threshold = floor_e * pow(10.0, PAUSE_FLOOR_MARGIN_DB / 10.0);
    }
    if (threshold > pow(10.0, PAUSE_THRESHOLD_CAP_DBFS / 10.0)) {
        threshold = pow(10.0, PAUSE_THRESHOLD_CAP_DBFS / 10.0);
    }
    p->floor_dbfs = floor_e > 0 ? 10.0 * log10(floor_e) : -HUGE_VAL;
    p->threshold_dbfs = 10.0 * log10(threshold);

    for (s = 0; s <= p->n_records; s++) {
        const int quiet = s < p->n_records && (s < lead || a->energy[s - lead] * g2 <= threshold);
        if (s < p->n_records) {
            p->silent[s] = (unsigned char)quiet;
        }
        if (quiet) {
            run++;
            continue;
        }
        if (run > 0) {
            int64_t start = (s - run) * 20, dur = run * 20;
            /* The last record may reach past the program (A.13). */
            if (start + dur > p->duration_ms) {
                dur = p->duration_ms - start;
            }
            if (dur >= (int64_t)p->min_pause_ms) {
                if (p->n_pauses == cap) {
                    pause_entry *grown;
                    cap = cap ? cap * 2 : 256;
                    grown = realloc(p->pauses, cap * sizeof *grown);
                    if (grown == NULL) {
                        say("out of memory");
                        return 0;
                    }
                    p->pauses = grown;
                }
                p->pauses[p->n_pauses].start_ms = (uint32_t)start;
                p->pauses[p->n_pauses].dur_ms = (uint32_t)dur;
                p->n_pauses++;
            }
        }
        run = 0;
    }
    return 1;
}

typedef enum reset_mode { RESET_AUTO, RESET_ALWAYS, RESET_NEVER } reset_mode;

/*
 * A.10: a boundary is inside a pause when the pause covers the whole span
 * from RESET_MARGIN_MS before packet P(k) starts to RESET_MARGIN_MS after
 * the convergence window ends. A span that would start before media time
 * 0 is not covered: there is nothing there to be a pause.
 */
static void plan_resets(const plan *p, chapter *ch, size_t n, reset_mode mode)
{
    const int64_t before = RESET_MARGIN_MS / 20;
    const int64_t after = (RESET_CONVERGENCE_MS + RESET_MARGIN_MS) / 20;
    size_t k;

    for (k = 0; k < n; k++) {
        const int64_t pk = (int64_t)(ch[k].media_ms / 20);
        int64_t s;

        ch[k].packet = pk;
        ch[k].in_pause = pk - before >= 0 && pk + after <= p->n_records;
        for (s = pk - before; ch[k].in_pause && s < pk + after; s++) {
            ch[k].in_pause = p->silent[s];
        }
        /* P(0) is 0 and independent by construction, and so is any other
         * chapter that starts on packet 0. */
        ch[k].reset = pk > 0 && pk < p->n_records &&
                      (mode == RESET_ALWAYS || (mode == RESET_AUTO && ch[k].in_pause));
    }
}

/* ---- Pass 2 ------------------------------------------------------------- */

typedef struct encoded {
    int64_t records[CLASS_COUNT], bytes[CLASS_COUNT]; /* payload bytes, no framing */
    int64_t dtx;
    double input_peak; /* largest sample fed to the encoder */
    loudness stored;   /* measured on the decoded output (A.5) */
} encoded;

/* The two benchmark overrides. As set here they leave the profile as
 * written. */
static long g_narration_bps = 0;
static int g_dtx = PROFILE_DTX;

static int apply_settings(OpusEncoder *enc, const profile_setting *s, int channels)
{
    const long bitrate = s == &PROFILE_SETTINGS[CLASS_NARRATION] && g_narration_bps
                             ? g_narration_bps : s->bitrate;
    return opus_encoder_ctl(enc, OPUS_SET_BITRATE((opus_int32)bitrate)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_VBR(1)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(0)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(PROFILE_COMPLEXITY)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_SIGNAL(s->signal)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_MAX_BANDWIDTH(s->max_bandwidth)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_DTX(g_dtx)) == OPUS_OK &&
           opus_encoder_ctl(enc, OPUS_SET_FORCE_CHANNELS(s->force_mono && channels == 2
                                                             ? 1 : OPUS_AUTO)) == OPUS_OK;
}

static int encode(source *s, const analysis *a, const plan *p, const chapter *chapters,
                  size_t n_chapters, FILE *packets, uint8_t *peaks, int64_t n_peaks,
                  FILE *dump, encoded *e)
{
    const size_t ch = (size_t)p->channels;
    const float gain = (float)pow(10.0, p->gain_db / 20.0);
    float *buf = malloc((size_t)FRAME * ch * sizeof *buf);
    float *out = malloc((size_t)FRAME * ch * sizeof *out);
    float *peak_f = calloc((size_t)n_peaks, sizeof *peak_f);
    ebur128_state *st = meter_new(p->channels);
    OpusEncoder *enc;
    OpusDecoder *dec;
    unsigned char packet[MAX_PACKET];
    int err = 0, cur = -1, ok = 0;
    int64_t j, pos = 0; /* pos: the next program sample to fetch */
    size_t next_chapter = 0;

    memset(e, 0, sizeof *e);
    enc = opus_encoder_create(RATE, p->channels, p->application, &err);
    dec = opus_decoder_create(RATE, p->channels, &err);
    if (buf == NULL || out == NULL || peak_f == NULL || st == NULL || enc == NULL || dec == NULL) {
        say("cannot set up the encoder");
        goto done;
    }
    for (j = 0; j < p->n_records; j++) {
        /* The encoder is fed padded-input samples j x 960 onward. Program
         * sample q sits at padded sample q + head_pad. */
        const int64_t first = j * FRAME - p->head_pad; /* program sample of buf[0] */
        const int64_t lead = first < 0 ? -first : 0;
        const int64_t class_at = (first < 0 ? 0 : first) / FRAME / CLASSIFY_WINDOW_FRAMES;
        const int cls = a->cls[class_at < a->windows ? class_at : a->windows - 1];
        long got = 0, i, want;
        opus_int32 len;
        unsigned char plen[2];
        int reset = 0, n;
        size_t c;

        memset(buf, 0, (size_t)FRAME * ch * sizeof *buf);
        want = (long)(FRAME - lead);
        if (want > 0 && pos < s->n48) {
            got = src_read(s, buf + (size_t)lead * ch, want);
            if (got < 0) {
                goto done;
            }
        }
        for (i = 0; i < got; i++) {
            /* A.13: the waveform is the program as fed to the encoder,
             * placed in media time. Program sample q is media sample
             * q + pre_skip. */
            const int64_t bucket = (pos + i + p->pre_skip) / ((int64_t)WAVEFORM_INTERVAL * 4800);
            for (c = 0; c < ch; c++) {
                float *v = &buf[((size_t)lead + (size_t)i) * ch + c];
                const float mag = (float)fabs(*v *= gain);
                if (bucket < n_peaks && mag > peak_f[bucket]) {
                    peak_f[bucket] = mag;
                }
                if (mag > e->input_peak) {
                    e->input_peak = mag;
                }
            }
        }
        pos += got;
        if (dump != NULL && fwrite(buf, sizeof *buf, (size_t)FRAME * ch, dump) != (size_t)FRAME * ch) {
            say("cannot write the encoder-input dump");
            goto done;
        }

        while (next_chapter < n_chapters && chapters[next_chapter].packet <= j) {
            reset |= chapters[next_chapter].packet == j && chapters[next_chapter].reset;
            next_chapter++;
        }
        if (reset && opus_encoder_ctl(enc, OPUS_RESET_STATE) != OPUS_OK) {
            say("encoder reset failed");
            goto done;
        }
        /* A.10: a reset is followed by re-applying every setting. */
        if ((reset || cls != cur) && !apply_settings(enc, &PROFILE_SETTINGS[cls], p->channels)) {
            say("the encoder refused a profile setting");
            goto done;
        }
        cur = cls;

        len = opus_encode_float(enc, buf, FRAME, packet, MAX_PACKET);
        if (len < 1) {
            say("encode: %s", opus_strerror(len));
            goto done;
        }
        /* The writer trusts packets, so this is where one 20 ms frame per
         * packet is asserted (docs/packaging-input.md). */
        if (opus_packet_get_nb_frames(packet, len) != 1 ||
            opus_packet_get_samples_per_frame(packet, RATE) != FRAME) {
            say("record %lld is not one 20 ms frame", (long long)j);
            goto done;
        }
        /* A.10: DTX packets are stored, whatever the encoder advises. */
        plen[0] = (unsigned char)(len & 0xFF);
        plen[1] = (unsigned char)(len >> 8);
        if (fwrite(plen, 1, 2, packets) != 2 ||
            fwrite(packet, 1, (size_t)len, packets) != (size_t)len) {
            say("cannot write the packets");
            goto done;
        }
        e->records[cls]++;
        e->bytes[cls] += len;
        e->dtx += len <= 2;

        /* A.5: the stored loudness is that of the decoded output. */
        n = opus_decode_float(dec, packet, len, out, FRAME, 0);
        if (n != FRAME) {
            say("record %lld does not decode to 960 samples", (long long)j);
            goto done;
        }
        if ((j + 1) * FRAME > p->total_samples) {
            n = (int)(p->total_samples - j * FRAME);
        }
        if (n > 0 && ebur128_add_frames_float(st, out, (size_t)n) != EBUR128_SUCCESS) {
            say("loudness meter failed");
            goto done;
        }
    }
    for (j = 0; j < n_peaks; j++) {
        /* A.13: round(255 x peak), full scale as 1.0. */
        const double v = floor(255.0 * (double)peak_f[j] + 0.5);
        peaks[j] = (uint8_t)(v > 255 ? 255 : v);
    }
    ok = meter_read(st, p->channels, &e->stored);
    if (!ok) {
        say("loudness meter failed");
    }
done:
    if (st != NULL) {
        ebur128_destroy(&st);
    }
    if (enc != NULL) {
        opus_encoder_destroy(enc);
    }
    if (dec != NULL) {
        opus_decoder_destroy(dec);
    }
    free(buf);
    free(out);
    free(peak_f);
    return ok;
}

/* ---- The packaging input ------------------------------------------------ */

static char *join(const char *dir, const char *name)
{
    const size_t n = strlen(dir) + strlen(name) + 2;
    char *p = malloc(n);
    if (p != NULL) {
        snprintf(p, n, "%s/%s", dir, name);
    }
    return p;
}

static int copy_file(const char *from, const char *dir, const char *name)
{
    size_t len = 0;
    uint8_t *data = read_file(from, &len);
    char *to = join(dir, name);
    FILE *f = to ? fopen(to, "wb") : NULL;
    int ok = data != NULL && f != NULL && fwrite(data, 1, len, f) == len;

    if (f != NULL && fclose(f) != 0) {
        ok = 0;
    }
    if (data == NULL) {
        say("cannot read %s", from);
    } else if (!ok) {
        say("cannot write %s", name);
    }
    free(data);
    free(to);
    return ok;
}

/* ---- Transcript and sync chunks ------------------------------------------ */

typedef struct chunk_ref {
    int present;
    size_t raw_len;
} chunk_ref;

typedef struct text_plan {
    int word_level;
    chunk_ref *trsc;    /* one per chapter, or NULL with no transcript */
    chunk_ref **sync;   /* [edition][chapter] */
    size_t n_editions;
} text_plan;

/* A non-negative integer member that fits a u32-sized time or length. */
static int get_u32(const json_value *o, const char *key, uint64_t *out)
{
    const json_value *v = json_get(o, key);
    if (v == NULL || v->type != JSON_INT || v->negative || v->overflow ||
        v->magnitude > UINT32_MAX) {
        return 0;
    }
    *out = v->magnitude;
    return 1;
}

/* Compress one chapter's stream and write it into the packaging input. */
static int write_chunk(const char *dir, const char *name, uint8_t *raw, size_t raw_len,
                       chunk_ref *ref)
{
    uint8_t *comp = NULL;
    size_t comp_len = 0;
    char *path = join(dir, name);
    FILE *f = NULL;
    int ok = 0;

    if (path != NULL && lfac_chunk_compress(raw, raw_len, &comp, &comp_len) == LFAC_OK) {
        f = fopen(path, "wb");
        ok = f != NULL && fwrite(comp, 1, comp_len, f) == comp_len;
        if (f != NULL && fclose(f) != 0) {
            ok = 0;
        }
    }
    if (!ok) {
        say("cannot write %s", name);
    }
    free(comp);
    free(path);
    free(raw);
    ref->present = 1;
    ref->raw_len = raw_len;
    return ok;
}

/*
 * Which chapter a media time falls in: the last record that starts at or
 * before it (A.7). A parent that shares its start with its first child
 * therefore has an empty span and gets no chunk. Times arrive in order,
 * so the search only moves forward.
 */
static size_t chapter_of(const manifest *m, uint64_t media_ms, size_t from)
{
    while (from + 1 < m->n_chapters && m->chapters[from + 1].media_ms <= media_ms) {
        from++;
    }
    return from;
}

/* Returns 0, or the exit status to stop with. */
static int build_transcript(const manifest *m, uint64_t shift, const char *dir, text_plan *tp,
                            arena *a)
{
    const json_value *t = m->transcript, *g, *spans;
    lfac_text_span *run;
    size_t i, k = 0, run_len = 0;
    uint64_t prev = 0;

    if (t == NULL) {
        return 0;
    }
    g = json_get(t, "granularity");
    spans = json_get(t, "spans");
    if (t->type != JSON_OBJECT || t->count != 2 || g == NULL || g->type != JSON_STRING ||
        spans == NULL || spans->type != JSON_ARRAY) {
        return bad("transcript must have exactly granularity and spans");
    }
    if (g->str_len == 4 && memcmp(g->str, "word", 4) == 0) {
        tp->word_level = 1;
    } else if (g->str_len != 8 || memcmp(g->str, "sentence", 8) != 0) {
        return bad("transcript.granularity must be \"sentence\" or \"word\"");
    }
    tp->trsc = arena_alloc(a, m->n_chapters * sizeof *tp->trsc);
    run = arena_alloc(a, (spans->count + 1) * sizeof *run);
    if (tp->trsc == NULL || run == NULL) {
        return EXIT_USAGE;
    }
    for (i = 0; i <= spans->count; i++) {
        const json_value *sp = i < spans->count ? spans->items[i] : NULL, *text, *words;
        uint64_t start = 0, dur = 0, media = 0;
        size_t kk = k, w;
        lfac_word *wd = NULL;

        if (sp != NULL) {
            text = json_get(sp, "text");
            words = json_get(sp, "words");
            if (sp->type != JSON_OBJECT || !get_u32(sp, "start", &start) ||
                !get_u32(sp, "dur", &dur) || text == NULL || text->type != JSON_STRING ||
                text->bad_unicode || text->str_len > UINT32_MAX ||
                sp->count != 3u + (words != NULL)) {
                return bad("transcript span %zu must have start, dur and text", i);
            }
            if ((words != NULL) != tp->word_level || (words != NULL && words->type != JSON_ARRAY)) {
                return bad("transcript span %zu: words is given at word granularity, as an "
                           "array, and not otherwise", i);
            }
            media = start + shift;
            if (i > 0 && media < prev) {
                return bad("transcript span %zu starts before the one ahead of it", i);
            }
            kk = chapter_of(m, media, k);
        }
        /* A change of chapter, or the end, closes the run. */
        if ((sp == NULL || kk != k) && run_len > 0) {
            uint8_t *raw = NULL;
            size_t raw_len = 0;
            char name[40];
            if (lfac_span_stream_encode(run, run_len, tp->word_level, &raw, &raw_len) != LFAC_OK) {
                say("out of memory");
                return EXIT_USAGE;
            }
            snprintf(name, sizeof name, "trsc-%zu.zst", k);
            if (!write_chunk(dir, name, raw, raw_len, &tp->trsc[k])) {
                return EXIT_USAGE;
            }
            run_len = 0;
        }
        if (sp == NULL) {
            break;
        }
        if (kk != k || run_len == 0) {
            k = kk;
            /* A.8: the first span's delta is from the chapter's start. */
            prev = m->chapters[k].media_ms;
            if (media < prev) {
                return bad("transcript span %zu starts before the first chapter", i);
            }
        }
        if (words != NULL && words->count > 0) {
            wd = arena_alloc(a, words->count * sizeof *wd);
            if (wd == NULL) {
                return EXIT_USAGE;
            }
            for (w = 0; w < words->count; w++) {
                uint64_t ws = 0, off = 0, len = 0;
                const json_value *wv = words->items[w];
                if (wv->type != JSON_OBJECT || wv->count != 3 || !get_u32(wv, "start", &ws) ||
                    !get_u32(wv, "off", &off) || !get_u32(wv, "len", &len) || ws < start ||
                    off > text->str_len || len > text->str_len - off) {
                    return bad("transcript span %zu, word %zu: needs start (not before the "
                               "span's), and off and len inside the text", i, w);
                }
                wd[w].start_delta_ms = (uint32_t)(ws - start);
                wd[w].off = (uint32_t)off;
                wd[w].len = (uint32_t)len;
            }
        }
        if (media - prev > UINT32_MAX) {
            return bad("transcript span %zu is too far from the one before it", i);
        }
        run[run_len].start_delta_ms = (uint32_t)(media - prev);
        run[run_len].dur_ms = (uint32_t)dur;
        run[run_len].text = text->str;
        run[run_len].text_len = (uint32_t)text->str_len;
        run[run_len].words = wd;
        run[run_len].word_count = words != NULL ? (uint32_t)words->count : 0;
        run_len++;
        prev = media;
    }
    return 0;
}

static int hex_nibble(unsigned c)
{
    return c >= '0' && c <= '9' ? (int)(c - '0') : c >= 'a' && c <= 'f' ? (int)(c - 'a' + 10) : -1;
}

static int build_edition(const manifest *m, const json_value *ed, size_t e, uint64_t shift,
                         const char *dir, text_plan *tp, arena *a)
{
    const json_value *anchors = json_get(ed, "anchors");
    lfac_anchor *run;
    size_t i, k = 0, run_len = 0;
    uint64_t prev = m->chapters[0].media_ms, last_media = 0;
    int any = 0;

    if (ed->type != JSON_OBJECT || anchors == NULL || anchors->type != JSON_ARRAY) {
        return bad("sync edition %zu must be an object with an anchors array", e);
    }
    tp->sync[e] = arena_alloc(a, m->n_chapters * sizeof *tp->sync[e]);
    run = arena_alloc(a, (anchors->count + 1) * sizeof *run);
    if (tp->sync[e] == NULL || run == NULL) {
        return EXIT_USAGE;
    }
    for (i = 0; i <= anchors->count; i++) {
        const json_value *an = i < anchors->count ? anchors->items[i] : NULL;
        const json_value *kind = NULL, *loc = NULL, *loc_hex = NULL, *audio = NULL;
        uint8_t flags = 0, *bytes = NULL;
        size_t kk = k, n_bytes = 0, j;
        uint64_t media = last_media;

        if (an != NULL) {
            if (an->type != JSON_OBJECT) {
                return bad("sync edition %zu, anchor %zu must be an object", e, i);
            }
            kind = json_get(an, "kind");
            loc = json_get(an, "locator");
            loc_hex = json_get(an, "locator_hex");
            audio = json_get(an, "audio");
            if (an->count != (size_t)(kind != NULL) + (size_t)(loc != NULL) +
                                 (size_t)(loc_hex != NULL) + (size_t)(audio != NULL)) {
                return bad("sync edition %zu, anchor %zu has a key that is not audio, locator, "
                           "locator_hex or kind", e, i);
            }
            if (kind != NULL && kind->type == JSON_STRING && kind->str_len == 10 &&
                memcmp(kind->str, "audio_only", 10) == 0) {
                flags = LFAC_ANCHOR_AUDIO_ONLY;
            } else if (kind != NULL && kind->type == JSON_STRING && kind->str_len == 9 &&
                       memcmp(kind->str, "text_only", 9) == 0) {
                flags = LFAC_ANCHOR_TEXT_ONLY;
            } else if (kind != NULL) {
                return bad("sync edition %zu, anchor %zu: kind is \"audio_only\" or "
                           "\"text_only\"", e, i);
            }
            /* A.9: an AUDIO_ONLY anchor has no locator, and a TEXT_ONLY
             * anchor has no time of its own. */
            if ((flags == LFAC_ANCHOR_AUDIO_ONLY) == (loc != NULL || loc_hex != NULL) ||
                (loc != NULL && loc_hex != NULL) || (flags == LFAC_ANCHOR_TEXT_ONLY) == (audio != NULL)) {
                return bad("sync edition %zu, anchor %zu: an audio_only anchor has audio and no "
                           "locator, a text_only anchor has a locator and no audio, and any "
                           "other has both", e, i);
            }
            if (loc != NULL) {
                if (loc->type != JSON_STRING || loc->bad_unicode || loc->str_len > UINT32_MAX) {
                    return bad("sync edition %zu, anchor %zu: locator must be a string", e, i);
                }
                /* The JSON value outlives the run, so it is used in place. */
                n_bytes = loc->str_len;
            } else if (loc_hex != NULL) {
                if (loc_hex->type != JSON_STRING || loc_hex->str_len % 2 != 0) {
                    return bad("sync edition %zu, anchor %zu: locator_hex must be hex", e, i);
                }
                n_bytes = loc_hex->str_len / 2;
                bytes = arena_alloc(a, n_bytes + 1);
                if (bytes == NULL) {
                    return EXIT_USAGE;
                }
                for (j = 0; j < n_bytes; j++) {
                    const int hi = hex_nibble(loc_hex->str[2 * j]);
                    const int lo = hex_nibble(loc_hex->str[2 * j + 1]);
                    if (hi < 0 || lo < 0) {
                        return bad("sync edition %zu, anchor %zu: locator_hex must be lowercase "
                                   "hex", e, i);
                    }
                    bytes[j] = (uint8_t)(hi * 16 + lo);
                }
            }
            if (audio != NULL) {
                uint64_t t = 0;
                if (!get_u32(an, "audio", &t)) {
                    return bad("sync edition %zu, anchor %zu: audio must be a time in "
                               "milliseconds", e, i);
                }
                media = t + shift;
                if (any && media < last_media) {
                    return bad("sync edition %zu, anchor %zu comes before the one ahead of it",
                               e, i);
                }
                kk = chapter_of(m, media, k);
            }
            /* A TEXT_ONLY anchor sits at the time of the anchor before it,
             * in that anchor's chapter, so its delta is 0 (A.9). */
        }
        if ((an == NULL || kk != k) && run_len > 0) {
            uint8_t *raw = NULL;
            size_t raw_len = 0;
            char name[64];
            if (lfac_anchor_stream_encode(run, run_len, &raw, &raw_len) != LFAC_OK) {
                say("out of memory");
                return EXIT_USAGE;
            }
            snprintf(name, sizeof name, "sync-%zu-%zu.zst", e, k);
            if (!write_chunk(dir, name, raw, raw_len, &tp->sync[e][k])) {
                return EXIT_USAGE;
            }
            run_len = 0;
        }
        if (an == NULL) {
            break;
        }
        if (kk != k || run_len == 0) {
            k = kk;
            prev = m->chapters[k].media_ms; /* the first delta is from the chapter's start */
            if (flags == LFAC_ANCHOR_TEXT_ONLY) {
                /* Nothing with a time precedes it in this chapter. */
                media = prev;
            }
            if (media < prev) {
                return bad("sync edition %zu, anchor %zu comes before the first chapter", e, i);
            }
        }
        if (media - prev > UINT32_MAX) {
            return bad("sync edition %zu, anchor %zu is too far from the one before it", e, i);
        }
        run[run_len].audio_delta_ms = (uint32_t)(media - prev);
        run[run_len].aflags = flags;
        run[run_len].locator = loc != NULL ? loc->str : bytes;
        run[run_len].locator_len = (uint32_t)n_bytes;
        run_len++;
        prev = last_media = media;
        any = 1;
    }
    return 0;
}

static int build_text(const manifest *m, const plan *p, const char *dir, text_plan *tp, arena *a)
{
    /* Section 1: the same shift every chapter start gets. A span or an
     * anchor at source time 0 does move: only a chapter at 0 stays. */
    const uint64_t shift = (uint64_t)(p->pre_skip / 48);
    size_t e;
    int rc = build_transcript(m, shift, dir, tp, a);

    if (rc != 0 || m->sync == NULL) {
        return rc;
    }
    tp->sync = arena_alloc(a, m->sync->count * sizeof *tp->sync);
    if (tp->sync == NULL) {
        return EXIT_USAGE;
    }
    tp->n_editions = m->sync->count;
    for (e = 0; e < tp->n_editions; e++) {
        rc = build_edition(m, m->sync->items[e], e, shift, dir, tp, a);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

static void put_chunks(FILE *f, const chunk_ref *refs, size_t n, const char *prefix)
{
    size_t k;
    fputs("\"chunks\":[", f);
    for (k = 0; k < n; k++) {
        if (refs[k].present) {
            fprintf(f, "%s{\"path\":\"%s%zu.zst\",\"raw_len\":%zu}", k ? "," : "", prefix, k,
                    refs[k].raw_len);
        } else {
            fprintf(f, "%snull", k ? "," : "");
        }
    }
    fputc(']', f);
}

static int write_input_json(const char *dir, const manifest *m, const plan *p,
                            const encoded *e, const text_plan *tp, uint32_t quantum_ms)
{
    char *path = join(dir, "input.json");
    FILE *f = path ? fopen(path, "wb") : NULL;
    size_t i;
    uint32_t k;
    int first = 1, ok;

    free(path);
    if (f == NULL) {
        say("cannot write input.json");
        return 0;
    }
    fprintf(f, "{\"packaging_input_version\":1,\n\"header\":{\"channels\":%d,\"pre_skip\":%lld,"
               "\"duration_ms\":%lld,\"quantum_ms\":%u},\n\"meta\":{",
            p->channels, (long long)p->pre_skip, (long long)p->duration_ms, quantum_ms);
    for (i = 0; m->meta != NULL && i < m->meta->count; i++) {
        fputs(first ? "" : ",", f);
        put_string(f, m->meta->keys[i]->str, m->meta->keys[i]->str_len);
        fputc(':', f);
        put_value(f, m->meta->items[i]);
        first = 0;
    }
    if (e->stored.valid) {
        fprintf(f, "%s\"loudness\":{\"i_lufs\":", first ? "" : ",");
        put_float(f, e->stored.i_lufs);
        fputs(",\"lra\":", f);
        put_float(f, e->stored.lra);
        fputs(",\"tp_dbfs\":", f);
        put_float(f, e->stored.tp_dbfs);
        fputc('}', f);
        first = 0;
    }
    if (m->thumb != NULL) {
        fprintf(f, "%s\"cover_thumb\":\"thumb.jpg\"", first ? "" : ",");
    }
    fputs("},\n", f);
    if (m->cover != NULL) {
        fputs("\"cover\":\"cover.jpg\",\n", f);
    }
    fputs("\"chapters\":[", f);
    for (i = 0; i < m->n_chapters; i++) {
        fprintf(f, "%s\n{\"start_ms\":%llu,\"depth\":%llu,\"title\":", i ? "," : "",
                (unsigned long long)m->chapters[i].media_ms,
                (unsigned long long)m->chapters[i].depth);
        put_value(f, m->chapters[i].title);
        fputc('}', f);
    }
    fprintf(f, "],\n\"audio\":{\"packets\":\"audio.pkts\"},\n"
               "\"protection\":{\"key_granularity\":\"%s\","
               "\"elect_chunk_encryption\":{\"trsc\":%s,\"sync\":%s},\"protect\":null},\n",
            m->per_chapter_keys ? "chapter" : "title", m->elect_trsc ? "true" : "false",
            m->elect_sync ? "true" : "false");
    if (tp->trsc != NULL) {
        fprintf(f, "\"transcript\":{\"granularity\":%d,", tp->word_level ? 2 : 1);
        put_chunks(f, tp->trsc, m->n_chapters, "trsc-");
        fputs("},\n", f);
    }
    if (tp->n_editions > 0) {
        fputs("\"sync\":[", f);
        for (i = 0; i < tp->n_editions; i++) {
            /* The descriptor fields are passed through and judged where
             * every packaging input is judged. */
            static const char *const keys[] = {"edition_id", "locator_scheme",
                                               "anchor_granularity", "content_hash"};
            const json_value *ed = m->sync->items[i];
            char prefix[32];
            size_t j;
            fputs(i ? ",\n{" : "\n{", f);
            for (j = 0; j < sizeof keys / sizeof keys[0]; j++) {
                const json_value *v = json_get(ed, keys[j]);
                if (v != NULL) {
                    fprintf(f, "\"%s\":", keys[j]);
                    put_value(f, v);
                    fputc(',', f);
                }
            }
            snprintf(prefix, sizeof prefix, "sync-%zu-", i);
            put_chunks(f, tp->sync[i], m->n_chapters, prefix);
            fputc('}', f);
        }
        fputs("],\n", f);
    }
    fprintf(f, "\"footer\":{\"total_samples\":%lld,"
               "\"waveform\":{\"interval\":%d,\"peaks\":\"waveform.peaks\"},"
               "\"pause_map\":{\"min_pause_ms\":%u,\"entries\":[",
            (long long)p->total_samples, WAVEFORM_INTERVAL, p->min_pause_ms);
    for (k = 0; k < p->n_pauses; k++) {
        fprintf(f, "%s[%u,%u]", k ? "," : "", p->pauses[k].start_ms, p->pauses[k].dur_ms);
    }
    fputs("]}}}\n", f);
    ok = !ferror(f);
    if (fclose(f) != 0 || !ok) {
        say("cannot write input.json");
        return 0;
    }
    return 1;
}

static void remove_input(const char *dir, const text_plan *tp, size_t n_chapters)
{
    size_t e, k;
    char name[64]; /* "sync-" and ".zst" around two 20-digit size_t values */

    static const char *const names[] = {"input.json", "audio.pkts", "waveform.peaks",
                                        "thumb.jpg", "cover.jpg"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        char *p = join(dir, names[i]);
        if (p != NULL) {
            remove(p);
            free(p);
        }
    }
    for (e = 0; e <= tp->n_editions; e++) {
        for (k = 0; k < n_chapters; k++) {
            const chunk_ref *ref = e == 0 ? (tp->trsc ? &tp->trsc[k] : NULL)
                                          : (tp->sync[e - 1] ? &tp->sync[e - 1][k] : NULL);
            char *p;
            if (ref == NULL || !ref->present) {
                continue;
            }
            if (e == 0) {
                snprintf(name, sizeof name, "trsc-%zu.zst", k);
            } else {
                snprintf(name, sizeof name, "sync-%zu-%zu.zst", e - 1, k);
            }
            p = join(dir, name);
            if (p != NULL) {
                remove(p);
                free(p);
            }
        }
    }
    rmdir(dir);
}

/* ---- The report --------------------------------------------------------- */

static void put_db(FILE *f, double v)
{
    if (isfinite(v)) {
        fprintf(f, "%.3f", v);
    } else {
        fputs("null", f);
    }
}

static void put_loudness(FILE *f, const loudness *l)
{
    if (!l->valid) {
        fputs("null", f);
        return;
    }
    fputs("{\"i_lufs\":", f);
    put_db(f, l->i_lufs);
    fputs(",\"lra\":", f);
    put_db(f, l->lra);
    fputs(",\"tp_dbfs\":", f);
    put_db(f, l->tp_dbfs);
    fputc('}', f);
}

static void report(FILE *f, const source *s, const analysis *a, const plan *p,
                   const manifest *m, const encoded *e, uint32_t quantum_ms)
{
    int major = 0, minor = 0, patch = 0, c;
    int64_t w, start = 0, records = 0, bytes = 0;
    size_t k;

    ebur128_get_version(&major, &minor, &patch);
    fprintf(f, "{\"profile\":\"%s\",\"overrides\":{\"narration_bps\":%ld,\"dtx\":%s},\n"
               "\"versions\":{\"libopus\":\"%s\",\"libsoxr\":\"%s\","
               "\"libebur128\":\"%d.%d.%d\",\"libsndfile\":\"%s\"},\n",
            PROFILE_NAME, g_narration_bps, g_dtx ? "true" : "false", opus_get_version_string(), soxr_version(), major, minor, patch,
            sf_version_string());
    fprintf(f, "\"source\":{\"rate\":%d,\"channels\":%d,\"identical_channels\":%s,"
               "\"frames\":%lld,\"resampled\":%s,"
               "\"resampler\":\"%s\",\"frames_48k\":%lld,\"loudness\":",
            s->info.samplerate, s->info.channels, s->fold ? "true" : "false",
            (long long)s->n_src, s->rs ? "true" : "false",
            s->rs ? PROFILE_SOXR_RECIPE_NAME : "none", (long long)s->n48);
    put_loudness(f, &a->source);
    fputs("},\n\"normalize\":{\"enabled\":", f);
    fputs(p->normalize ? "true" : "false", f);
    fputs(",\"target_lufs\":", f);
    put_db(f, p->target_lufs);
    fputs(",\"gain_db\":", f);
    put_db(f, p->gain_db);
    fputs(",\"shortfall_db\":", f);
    put_db(f, p->normalize ? p->wanted_db - p->gain_db : 0.0);
    fputs(",\"encoder_input_sample_peak_dbfs\":", f);
    put_db(f, e->input_peak > 0 ? 20.0 * log10(e->input_peak) : -HUGE_VAL);
    fprintf(f, "},\n\"encoder\":{\"application\":\"%s\",\"lookahead\":%d,\"head_pad\":%lld,"
               "\"pre_skip\":%lld},\n",
            p->application == OPUS_APPLICATION_VOIP ? "voip" : "audio", (int)p->lookahead,
            (long long)p->head_pad, (long long)p->pre_skip);
    fprintf(f, "\"program\":{\"channels\":%d,\"total_samples\":%lld,\"duration_ms\":%lld,"
               "\"records\":%lld,\"dtx_records\":%lld,\"quantum_ms\":%u},\n\"classes\":{",
            p->channels, (long long)p->total_samples, (long long)p->duration_ms,
            (long long)p->n_records, (long long)e->dtx, quantum_ms);
    for (c = 0; c < CLASS_COUNT; c++) {
        /* Payload bits over the time the class covers. The 0.8 kbps of
         * record framing (A.10) is not in this figure. */
        fprintf(f, "%s\"%s\":{\"records\":%lld,\"payload_bytes\":%lld,\"kbps\":", c ? "," : "",
                PROFILE_SETTINGS[c].name, (long long)e->records[c], (long long)e->bytes[c]);
        if (e->records[c] > 0) {
            fprintf(f, "%.3f}", (double)e->bytes[c] * 8.0 / ((double)e->records[c] * 20.0));
        } else {
            fputs("null}", f);
        }
        records += e->records[c];
        bytes += e->bytes[c];
    }
    fprintf(f, "},\n\"kbps\":%.3f,\n\"segments\":[",
            records ? (double)bytes * 8.0 / ((double)records * 20.0) : 0.0);
    for (w = 1; w <= a->windows; w++) {
        if (w == a->windows || a->cls[w] != a->cls[start]) {
            /* Source time: the classifier works on the program, before
             * the shift to media time. */
            fprintf(f, "%s{\"start_ms\":%lld,\"end_ms\":%lld,\"class\":\"%s\"}", start ? "," : "",
                    (long long)(start * CLASSIFY_WINDOW_FRAMES * 20),
                    (long long)(w * CLASSIFY_WINDOW_FRAMES * 20),
                    PROFILE_SETTINGS[a->cls[start]].name);
            start = w;
        }
    }
    fputs("],\n\"pauses\":{\"min_pause_ms\":", f);
    fprintf(f, "%u,\"count\":%u,\"noise_floor_dbfs\":", p->min_pause_ms, p->n_pauses);
    put_db(f, p->floor_dbfs);
    fputs(",\"threshold_dbfs\":", f);
    put_db(f, p->threshold_dbfs);
    fputs("},\n\"chapters\":[", f);
    for (k = 0; k < m->n_chapters; k++) {
        fprintf(f, "%s{\"source_ms\":%llu,\"media_ms\":%llu,\"packet\":%lld,\"in_pause\":%s,"
                   "\"reset\":%s}",
                k ? "," : "", (unsigned long long)m->chapters[k].source_ms,
                (unsigned long long)m->chapters[k].media_ms, (long long)m->chapters[k].packet,
                m->chapters[k].in_pause ? "true" : "false",
                m->chapters[k].reset ? "true" : "false");
    }
    fputs("],\n\"stored_loudness\":", f);
    put_loudness(f, &e->stored);
    fputs("}\n", f);
}

/* ---- main --------------------------------------------------------------- */

static void usage(void)
{
    fputs("usage: lfacenc --manifest <manifest.json> (-o <out.lfac> | "
          "--emit-packaging-input <dir>)\n"
          "               [--no-normalize] [--chapter-reset=auto|always|never]\n"
          "               [--key-granularity title|chapter]\n"
          "               [--elect-chunk-encryption trsc|sync|trsc,sync]\n"
          "               [--min-pause-ms=<n>] [--report=<file>]\n"
          "               [--narration-bitrate=<bps>] [--dtx|--no-dtx]   (for the benchmark)\n"
          "       lfacenc --measure <audio>\n",
          stderr);
}

static int sink_write(void *ctx, const void *data, size_t len)
{
    return fwrite(data, 1, len, ctx) == len ? 0 : 1;
}

/* The loudness of a file through the same path pass 1 uses. This is what
 * the EBU conformance signals are run through. */
static int measure(const char *path)
{
    source s;
    float *buf = NULL;
    ebur128_state *st = NULL;
    loudness l;
    int status = EXIT_USAGE;
    long n;

    if (!src_open(&s, path, 0)) {
        goto done;
    }
    if (s.channels > 6 || s.channels == 3 || s.channels == 4) {
        say("--measure takes 1, 2, 5 or 6 channels");
        goto done;
    }
    buf = malloc((size_t)CHUNK * (size_t)s.channels * sizeof *buf);
    st = meter_new(s.channels);
    if (buf == NULL || st == NULL) {
        say("out of memory");
        goto done;
    }
    while ((n = src_read(&s, buf, CHUNK)) > 0) {
        if (ebur128_add_frames_float(st, buf, (size_t)n) != EBUR128_SUCCESS) {
            n = -1;
            break;
        }
    }
    if (n < 0 || !meter_read(st, s.channels, &l)) {
        say("loudness meter failed");
        goto done;
    }
    printf("{\"rate\":%d,\"channels\":%d,\"loudness\":", s.info.samplerate, s.channels);
    put_loudness(stdout, &l);
    puts("}");
    status = 0;
done:
    if (st != NULL) {
        ebur128_destroy(&st);
    }
    free(buf);
    src_close(&s);
    return status;
}

int main(int argc, char **argv)
{
    const char *manifest_file = NULL, *out_path = NULL, *emit_dir = NULL, *report_path = NULL;
    const char *dump_path = NULL, *measure_path = NULL;
    int per_chapter_keys = 0, elect_trsc = 0, elect_sync = 0;
    long narration_bps = 0;
    reset_mode mode = PROFILE_CHAPTER_RESET;
    unsigned min_pause = PAUSE_MIN_MS_DEFAULT;
    int normalize = 1, status = EXIT_USAGE, i, have_src = 0, have_pkg = 0, made_dir = 0;
    char tmp[64];
    const char *dir = NULL;
    char *path = NULL;
    FILE *packets = NULL, *dump = NULL, *f;
    uint8_t *peaks = NULL;
    int64_t n_peaks = 0;
    uint32_t quantum = SEEK_QUANTUM_MS;
    size_t k;
    manifest m;
    source s;
    analysis a;
    plan p;
    encoded e;
    text_plan tp;
    pkg_input in;
    pkg_error perr;
    OpusEncoder *probe;
    int err = 0;

    memset(&m, 0, sizeof m);
    memset(&a, 0, sizeof a);
    memset(&p, 0, sizeof p);
    memset(&e, 0, sizeof e);
    memset(&tp, 0, sizeof tp);
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--manifest") == 0 && i + 1 < argc) {
            manifest_file = argv[++i];
        } else if (strcmp(arg, "-o") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(arg, "--emit-packaging-input") == 0 && i + 1 < argc) {
            emit_dir = argv[++i];
        } else if (strcmp(arg, "--measure") == 0 && i + 1 < argc) {
            measure_path = argv[++i];
        } else if (strcmp(arg, "--key-granularity") == 0 && i + 1 < argc) {
            /* Fixed when the file is packaged: it sizes PROT (A.6). */
            const char *g = argv[++i];
            if (strcmp(g, "chapter") == 0) {
                per_chapter_keys = 1;
            } else if (strcmp(g, "title") != 0) {
                usage();
                return EXIT_USAGE;
            }
        } else if (strcmp(arg, "--elect-chunk-encryption") == 0 && i + 1 < argc) {
            /* Also fixed at packaging: sflags bit 1 on the named sections
             * (A.8). It takes effect when the file is protected. */
            const char *which = argv[++i];
            if (strcmp(which, "trsc") == 0) {
                elect_trsc = 1;
            } else if (strcmp(which, "sync") == 0) {
                elect_sync = 1;
            } else if (strcmp(which, "trsc,sync") == 0 || strcmp(which, "sync,trsc") == 0) {
                elect_trsc = elect_sync = 1;
            } else {
                usage();
                return EXIT_USAGE;
            }
        } else if (strncmp(arg, "--narration-bitrate=", 20) == 0) {
            /* For the benchmark: override the profile's narration
             * bitrate and leave the rest alone. */
            char *end;
            narration_bps = strtol(arg + 20, &end, 10);
            if (*end != '\0' || narration_bps < 6000 || narration_bps > 510000) {
                say("--narration-bitrate is in bits per second, from 6000 to 510000");
                return EXIT_USAGE;
            }
        } else if (strcmp(arg, "--dtx") == 0) {
            /* Also for the benchmark: what DTX would save is the
             * difference between a run with this and one without. The
             * profile has it off. */
            g_dtx = 1;
        } else if (strcmp(arg, "--no-dtx") == 0) {
            g_dtx = 0;
        } else if (strcmp(arg, "--no-normalize") == 0) {
            normalize = 0;
        } else if (strcmp(arg, "--chapter-reset=auto") == 0) {
            mode = RESET_AUTO;
        } else if (strcmp(arg, "--chapter-reset=always") == 0) {
            mode = RESET_ALWAYS;
        } else if (strcmp(arg, "--chapter-reset=never") == 0) {
            mode = RESET_NEVER;
        } else if (strncmp(arg, "--min-pause-ms=", 15) == 0) {
            char *end;
            const long v = strtol(arg + 15, &end, 10);
            /* A.13: a writer should not exceed 200 ms. A pause is a run
             * of 20 ms frames, so less than one frame means nothing. */
            if (*end != '\0' || v < 20 || v > PAUSE_MIN_MS_LIMIT) {
                say("--min-pause-ms must be from 20 to %d", PAUSE_MIN_MS_LIMIT);
                return EXIT_USAGE;
            }
            min_pause = (unsigned)v;
        } else if (strncmp(arg, "--report=", 9) == 0) {
            report_path = arg + 9;
        } else if (strncmp(arg, "--dump-encoder-input=", 21) == 0) {
            /* For the tests: the exact samples the encoder was fed, as
             * raw 32-bit floats. */
            dump_path = arg + 21;
        } else {
            usage();
            return EXIT_USAGE;
        }
    }
    if (measure_path != NULL) {
        return measure(measure_path);
    }
    g_narration_bps = narration_bps;
    if (manifest_file == NULL || (out_path == NULL) == (emit_dir == NULL)) {
        usage();
        return EXIT_USAGE;
    }

    status = manifest_load(&m, manifest_file);
    if (status != 0) {
        goto done;
    }
    m.per_chapter_keys = per_chapter_keys;
    m.elect_trsc = elect_trsc && m.transcript != NULL;
    m.elect_sync = elect_sync && m.sync != NULL;
    if (m.elect_trsc != elect_trsc || m.elect_sync != elect_sync) {
        fputs("rejected: --elect-chunk-encryption names a section the manifest has no data "
              "for\n", stderr);
        status = EXIT_REJECTED;
        goto done;
    }
    status = EXIT_USAGE;
    if (!src_open(&s, m.audio, 1)) {
        have_src = 1;
        goto done;
    }
    have_src = 1;
    if (s.channels > 2) {
        fprintf(stderr, "rejected: the source has %d channels, and LFAC carries 1 or 2\n",
                s.channels);
        status = EXIT_REJECTED;
        goto done;
    }

    /* ---- Pass 1 ---- */
    if (!analyze(&s, &a) || !classify(&a)) {
        goto done;
    }

    p.channels = s.channels;
    /* libopus rejects a change of application after the first frame, so
     * it is chosen per file. */
    p.application = a.class_windows[CLASS_MIXED] + a.class_windows[CLASS_MUSIC] == 0
                        ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_AUDIO;
    /* A.10: the priming length is queried, never assumed. */
    probe = opus_encoder_create(RATE, p.channels, p.application, &err);
    if (probe == NULL || opus_encoder_ctl(probe, OPUS_GET_LOOKAHEAD(&p.lookahead)) != OPUS_OK) {
        say("cannot query the encoder lookahead");
        goto done;
    }
    opus_encoder_destroy(probe);
    p.head_pad = (FRAME - (p.lookahead % FRAME)) % FRAME;
    p.pre_skip = p.head_pad + p.lookahead;
    p.total_samples = p.pre_skip + s.n48;
    p.n_records = (p.total_samples + FRAME - 1) / FRAME;
    p.duration_ms = (p.total_samples + 47) / 48;
    p.min_pause_ms = min_pause;

    /* Normalize toward the target, which is -18 LUFS for stereo and -21
     * for mono, without clipping. The formula is the
     * rule: it stops a boost at the ceiling, and it also attenuates a
     * source that already peaks above the ceiling. There is no limiter. */
    p.target_lufs = p.channels == 1 ? PROFILE_TARGET_LUFS_MONO : PROFILE_TARGET_LUFS_STEREO;
    p.normalize = normalize && a.source.valid;
    if (p.normalize) {
        const double to_ceiling = PROFILE_CEILING_DBTP - a.source.tp_dbfs;
        p.wanted_db = p.target_lufs - a.source.i_lufs;
        p.gain_db = p.wanted_db < to_ceiling ? p.wanted_db : to_ceiling;
        if (p.gain_db < p.wanted_db) {
            say("the true-peak ceiling binds: gain is %+.2f dB, and the file misses %.1f LUFS "
                "by %.2f dB",
                p.gain_db, p.target_lufs, p.wanted_db - p.gain_db);
        }
    } else if (normalize) {
        say("the source is silent: nothing to normalize");
    }

    /* Section 1: manifest times are source time. Every one moves by
     * pre_skip / 48 ms, except a chapter at source time 0, which stays. */
    for (k = 0; k < m.n_chapters; k++) {
        m.chapters[k].media_ms = m.chapters[k].source_ms == 0
                                     ? 0 : m.chapters[k].source_ms + (uint64_t)(p.pre_skip / 48);
    }
    if (!find_pauses(&a, &p)) {
        goto done;
    }
    plan_resets(&p, m.chapters, m.n_chapters, mode);

    /* ---- Pass 2, into a packaging input ---- */
    if (emit_dir != NULL) {
        dir = emit_dir;
    } else {
        /* mkdir fails on a name that exists, so a name that is taken,
         * by a directory or a link, is never used. */
        for (i = 0; i < 100; i++) {
            snprintf(tmp, sizeof tmp, "/tmp/lfacenc-%ld-%d", (long)getpid(), i);
            if (mkdir(tmp, 0700) == 0) {
                break;
            }
        }
        if (i == 100) {
            say("cannot create a working directory");
            goto done;
        }
        dir = tmp;
        made_dir = 1;
    }
    n_peaks = (p.duration_ms + WAVEFORM_INTERVAL * 100 - 1) / (WAVEFORM_INTERVAL * 100);
    peaks = calloc((size_t)n_peaks + 1, 1);
    path = join(dir, "audio.pkts");
    packets = path ? fopen(path, "wb") : NULL;
    free(path);
    if (dump_path != NULL) {
        dump = fopen(dump_path, "wb");
    }
    if (peaks == NULL || packets == NULL || (dump_path != NULL && dump == NULL)) {
        say("cannot create the packaging input in %s", dir);
        goto done;
    }
    if (!src_rewind(&s) ||
        !encode(&s, &a, &p, m.chapters, m.n_chapters, packets, peaks, n_peaks, dump, &e)) {
        goto done;
    }
    i = fclose(packets);
    packets = NULL;
    if (i != 0) {
        say("cannot write the packets");
        goto done;
    }
    if (!e.stored.valid) {
        say("the decoded program is silent: META carries no loudness");
    }
    path = join(dir, "waveform.peaks");
    f = path ? fopen(path, "wb") : NULL;
    free(path);
    if (f == NULL || fwrite(peaks, 1, (size_t)n_peaks, f) != (size_t)n_peaks || fclose(f) != 0) {
        say("cannot write the waveform");
        goto done;
    }
    if ((m.thumb != NULL && !copy_file(m.thumb, dir, "thumb.jpg")) ||
        (m.cover != NULL && !copy_file(m.cover, dir, "cover.jpg"))) {
        goto done;
    }

    /* A.7 puts records in time order, and the chunks are cut along them. */
    for (k = 1; k < m.n_chapters; k++) {
        if (m.chapters[k].source_ms < m.chapters[k - 1].source_ms) {
            status = bad("chapter %zu starts before the one ahead of it", k);
            goto done;
        }
    }
    i = build_text(&m, &p, dir, &tp, &m.a);
    if (i != 0) {
        status = i;
        goto done;
    }

    /* docs/packaging-input.md: quantum_ms is given to a writer, and
     * raising it to fit the 2 MiB core is this tool's job. */
    for (;;) {
        pkg_result r;
        int fit;

        if (!write_input_json(dir, &m, &p, &e, &tp, quantum)) {
            goto done;
        }
        r = pkg_load(dir, &in, &perr);
        have_pkg = 1;
        if (r == PKG_REJECTED) {
            fprintf(stderr, "rejected, class %d: %s\n", perr.cls, perr.reason);
            status = EXIT_REJECTED;
            goto done;
        }
        if (r != PKG_OK) {
            say("%s", perr.reason);
            goto done;
        }
        fit = pkg_core_check(&in);
        if (fit == PKG_CORE_FITS) {
            break;
        }
        if (fit != PKG_CORE_TOO_BIG || (uint64_t)quantum * 2 > (uint64_t)p.duration_ms + 20) {
            fputs(fit == PKG_CORE_META_CAP
                      ? "rejected, class 3: META body exceeds 262 144 bytes (META-BODY-CAP)\n"
                      : "rejected, class 3: navigation core exceeds 2 MiB (HDR-CORE-BOUND)\n",
                  stderr);
            status = EXIT_REJECTED;
            goto done;
        }
        pkg_free(&in);
        have_pkg = 0;
        quantum *= 2;
    }

    if (out_path != NULL) {
        lfac_sink sink;
        lfac_status st;
        FILE *out = fopen(out_path, "wb");

        if (out == NULL) {
            say("cannot create %s", out_path);
            goto done;
        }
        sink.write = sink_write;
        sink.ctx = out;
        st = lfac_write_canonical(&in.w, &sink);
        if (fclose(out) != 0 && st == LFAC_OK) {
            st = LFAC_ERR_IO;
        }
        if (st != LFAC_OK) {
            /* A writer that refuses leaves no file behind. */
            remove(out_path);
            if (st == LFAC_ERR_REJECTED) {
                fputs("rejected, class 3: the writer refused the packaging input\n", stderr);
                status = EXIT_REJECTED;
            } else {
                say("%s", lfac_status_str(st));
            }
            goto done;
        }
    }

    f = report_path ? fopen(report_path, "wb") : stdout;
    if (f == NULL) {
        say("cannot write %s", report_path);
        goto done;
    }
    report(f, &s, &a, &p, &m, &e, quantum);
    if (f != stdout && fclose(f) != 0) {
        say("cannot write %s", report_path);
        goto done;
    }
    status = 0;

done:
    if (packets != NULL) {
        fclose(packets);
    }
    if (dump != NULL) {
        fclose(dump);
    }
    if (have_pkg) {
        pkg_free(&in);
    }
    if (made_dir) {
        remove_input(dir, &tp, m.n_chapters);
    }
    if (have_src) {
        src_close(&s);
    }
    analysis_free(&a);
    free(p.silent);
    free(p.pauses);
    free(peaks);
    arena_free(&m.a);
    return status;
}
