/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacdec: decode an LFAC file to WAV.
 *
 * --start and --duration go through the real seek path: one index lookup,
 * a read from the decode-start record, and a discard up to the requested
 * time (A.11). Nothing is decoded from zero and thrown away.
 *
 * The default output is 16-bit PCM, bit-exact with what libopus produces,
 * with no gain applied. The file carries a loudness measurement, not a
 * playback level: the target is the listener's (A.5), so gain is applied
 * only when asked for, and what was applied is always printed.
 *
 * A protected file needs --keys. Keys are matched to the file's key slots
 * by ID. With every key the whole file decodes. With only some chapter
 * keys a whole-file decode fails and says which chapters it cannot
 * decrypt; --chapters decodes the named ones, and --start and --duration
 * work inside any chapter whose key is held.
 *
 * Exit status: 0 written, 2 the file was rejected or cannot be decoded as
 * asked, 3 usage or I/O error.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <opus.h>

#include "filerw.h"
#include "filesrc.h"
#include "lfac/lfac_meta.h"
#include "lfac/lfac_protect.h"
#include "lfac/lfac_read.h"

#define EXIT_REJECTED 2
#define EXIT_USAGE 3

#define SAMPLES_PER_MS 48u   /* 48 kHz */
#define FRAME 960            /* A.10: every record is one 20 ms frame */
#define MAX_FRAME 5760       /* the most a single Opus packet can decode to */

/* The playback target when none is given: the same pair the encoding
 * profile normalizes to (tools/profile_v0.h). i_lufs is a
 * BS.1770 measurement, in which a mono program reads 3 LU lower than it
 * plays over two speakers. */
#define DEFAULT_TARGET_LUFS_STEREO (-18.0)
#define DEFAULT_TARGET_LUFS_MONO (-21.0)
#define DEFAULT_CEILING_DBTP (-1.0)  /* A.5: a ceiling below 0 dBTP is advisable */

static void usage(void)
{
    fputs("usage: lfacdec [options] <input.lfac> <output.wav>\n"
          "  --start <ms>          begin at this time, through the seek index\n"
          "  --duration <ms>       write at most this much\n"
          "  --keys <file>         keys for a protected file, one per line:\n"
          "                        <key_id hex> <key hex>\n"
          "  --chapters <list>     decode only these chapters, by index, comma-separated\n"
          "  --float               write 32-bit float, not 16-bit PCM\n"
          "  --apply-gain[=LUFS]   normalize from the stored loudness to a target,\n"
          "                        default -18.0, or -21.0 for a mono file, never past\n"
          "                        the true-peak ceiling\n"
          "  --ceiling=<dBTP>      true-peak ceiling for a boost, default -1.0\n"
          "  --dither-seed <n>     seed for the dither added when gain is applied\n"
          "                        to 16-bit output, default 0\n",
          stderr);
}

/* ---- WAV ---- */

static void le16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)(v >> 8);
}

static void le32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static int write_wav_header(FILE *f, int channels, int use_float, unsigned long data_bytes)
{
    unsigned char h[44];
    const unsigned bytes = use_float ? 4 : 2;

    memcpy(h, "RIFF", 4);
    le32(h + 4, 36 + data_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    le32(h + 16, 16);
    le16(h + 20, use_float ? 3 : 1); /* IEEE float, or integer PCM */
    le16(h + 22, (unsigned)channels);
    le32(h + 24, 48000);
    le32(h + 28, 48000ul * (unsigned)channels * bytes);
    le16(h + 32, (unsigned)channels * bytes);
    le16(h + 34, bytes * 8);
    memcpy(h + 36, "data", 4);
    le32(h + 40, data_bytes);
    return fwrite(h, 1, sizeof h, f) == sizeof h;
}

/* ---- dither ---- */

/* splitmix64: small, fixed, and the same on every platform, so a seed
 * names one exact output. */
static uint64_t rng_state;

static double uniform(void)
{
    uint64_t z = (rng_state += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    z ^= z >> 31;
    return (double)(z >> 11) * (1.0 / 9007199254740992.0); /* [0, 1) */
}

/* ---- gain ---- */

typedef struct gain_plan {
    int apply;       /* a non-unity gain is in effect */
    double db;       /* what is applied */
    double linear;
} gain_plan;

/*
 * The gain rule (A.5):
 *   gain = target - i_lufs
 *   if gain > 0: gain = min(gain, ceiling - tp_dbfs)   only a boost can clip
 * If the guard leaves no room for a requested boost, 0 dB is applied and
 * said so. The tool attenuates only when the requested gain is itself
 * negative. lra plays no part.
 */
static int plan_gain(lfac_reader *r, const lfac_source *src, double target, double ceiling,
                     gain_plan *g)
{
    const lfac_section *meta_sec = lfac_reader_find(r, LFAC_SECT_META);
    lfac_meta meta;
    void *storage = NULL;
    uint8_t *body;
    double requested, room;
    lfac_status st;

    if (meta_sec->body_len > LFAC_META_BODY_CAP) {
        fputs("lfacdec: META is larger than its cap; cannot read loudness\n", stderr);
        return 0;
    }
    body = malloc((size_t)meta_sec->body_len + 1);
    if (body == NULL) {
        return 0;
    }
    st = lfac_source_read(src, meta_sec->body_off, body, (size_t)meta_sec->body_len);
    if (st == LFAC_OK) {
        st = lfac_meta_decode(body, (size_t)meta_sec->body_len, &meta, &storage);
    }
    if (st != LFAC_OK) {
        fprintf(stderr, "lfacdec: cannot read META: %s\n", lfac_status_str(st));
        free(body);
        return 0;
    }
    if (!(meta.present & LFAC_META_LOUDNESS)) {
        /* A.5's keys are all optional. With no measurement there is no
         * gain to compute, and no value is assumed. */
        fputs("lfacdec: the file has no loudness measurement; --apply-gain cannot be used\n",
              stderr);
        lfac_meta_free(&meta, storage);
        free(body);
        return 0;
    }

    requested = target - meta.i_lufs;
    g->db = requested;
    if (requested > 0) {
        room = ceiling - meta.tp_dbfs;
        if (room <= 0) {
            g->db = 0;
            fprintf(stderr,
                    "gain: 0.00 dB applied. A boost of %+.2f dB was requested (target %.1f "
                    "LUFS, measured %.1f LUFS), but the file has no headroom: true peak "
                    "%.1f dBTP against a ceiling of %.1f dBTP.\n",
                    requested, target, meta.i_lufs, meta.tp_dbfs, ceiling);
        } else if (room < requested) {
            g->db = room;
            fprintf(stderr,
                    "gain: %+.2f dB applied, limited by the true-peak ceiling. %+.2f dB was "
                    "requested (target %.1f LUFS, measured %.1f LUFS); true peak %.1f dBTP "
                    "against a ceiling of %.1f dBTP leaves %.2f dB.\n",
                    g->db, requested, target, meta.i_lufs, meta.tp_dbfs, ceiling, room);
        } else {
            fprintf(stderr, "gain: %+.2f dB applied (target %.1f LUFS, measured %.1f LUFS).\n",
                    g->db, target, meta.i_lufs);
        }
    } else {
        fprintf(stderr, "gain: %+.2f dB applied (target %.1f LUFS, measured %.1f LUFS).\n",
                g->db, target, meta.i_lufs);
    }
    /* At exactly 0 dB nothing is touched, so the output stays bit-exact. */
    g->apply = g->db != 0.0;
    g->linear = pow(10.0, g->db / 20.0);
    lfac_meta_free(&meta, storage);
    free(body);
    return 1;
}

static int parse_u64(const char *s, uint64_t *out)
{
    char *end;
    if (*s == '\0' || *s == '-') {
        return 0;
    }
    *out = strtoull(s, &end, 10);
    return *end == '\0';
}

int main(int argc, char **argv)
{
    static opus_int16 pcm16[MAX_FRAME * 2];
    static float pcmf[MAX_FRAME * 2];
    static unsigned char outbuf[MAX_FRAME * 2 * 4];
    static uint8_t clear[65536];
    const char *in_path = NULL, *out_path = NULL, *keys_path = NULL, *chapter_list = NULL;
    struct range {
        uint64_t first, count;
    } *ranges = NULL;
    size_t n_ranges = 0, ri, k;
    int protected_file = 0, have_start = 0;
    uint64_t start_ms = 0, duration_ms = 0, seed = 0;
    int have_duration = 0, use_float = 0, want_gain = 0, i, status = EXIT_USAGE;
    double target = 0.0, ceiling = DEFAULT_CEILING_DBTP;
    int have_target = 0;
    lfac_filesrc fs;
    lfac_reader *r = NULL;
    lfac_packet_iter *it = NULL;
    const lfac_header *h;
    lfac_seek_point sp;
    lfac_status st;
    gain_plan gain = {0, 0.0, 1.0};
    uint64_t total, first, end, count = 0, discard, written = 0, clipped = 0, packet = 0;
    OpusDecoder *dec = NULL;
    FILE *out = NULL;
    int channels, err = 0;

    for (i = 1; i < argc; i++) {
        char *endp;
        if (strcmp(argv[i], "--start") == 0 && i + 1 < argc) {
            if (!parse_u64(argv[++i], &start_ms)) {
                usage();
                return EXIT_USAGE;
            }
            have_start = 1;
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            keys_path = argv[++i];
        } else if (strcmp(argv[i], "--chapters") == 0 && i + 1 < argc) {
            chapter_list = argv[++i];
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            if (!parse_u64(argv[++i], &duration_ms)) {
                usage();
                return EXIT_USAGE;
            }
            have_duration = 1;
        } else if (strcmp(argv[i], "--dither-seed") == 0 && i + 1 < argc) {
            if (!parse_u64(argv[++i], &seed)) {
                usage();
                return EXIT_USAGE;
            }
        } else if (strcmp(argv[i], "--float") == 0) {
            use_float = 1;
        } else if (strcmp(argv[i], "--apply-gain") == 0) {
            want_gain = 1;
        } else if (strncmp(argv[i], "--apply-gain=", 13) == 0) {
            want_gain = 1;
            have_target = 1;
            target = strtod(argv[i] + 13, &endp);
            if (endp == argv[i] + 13 || *endp != '\0' || !isfinite(target)) {
                usage();
                return EXIT_USAGE;
            }
        } else if (strncmp(argv[i], "--ceiling=", 10) == 0) {
            ceiling = strtod(argv[i] + 10, &endp);
            if (endp == argv[i] + 10 || *endp != '\0' || !isfinite(ceiling)) {
                usage();
                return EXIT_USAGE;
            }
        } else if (argv[i][0] == '-') {
            usage();
            return EXIT_USAGE;
        } else if (in_path == NULL) {
            in_path = argv[i];
        } else if (out_path == NULL) {
            out_path = argv[i];
        } else {
            usage();
            return EXIT_USAGE;
        }
    }
    if (in_path == NULL || out_path == NULL ||
        (chapter_list != NULL && (have_start || have_duration))) {
        usage();
        return EXIT_USAGE;
    }
    if (lfac_filesrc_open(&fs, in_path) != 0) {
        fprintf(stderr, "lfacdec: cannot open %s\n", in_path);
        return EXIT_USAGE;
    }

    st = lfac_reader_open(&fs.src, &r);
    if (st != LFAC_OK) {
        fprintf(stderr, "lfacdec: rejected: %s\n", lfac_status_str(st));
        status = EXIT_REJECTED;
        goto done;
    }
    h = lfac_reader_header(r);
    channels = h->channels;
    st = lfac_reader_load_protection(r);
    if (st != LFAC_OK) {
        fprintf(stderr, "lfacdec: rejected: %s\n", lfac_status_str(st));
        status = EXIT_REJECTED;
        goto done;
    }
    protected_file = (h->flags & LFAC_FLAG_ENCRYPTED) != 0;
    if (keys_path != NULL) {
        lfac_key *keys = NULL;
        size_t n_keys = 0;
        const int rc = lfac_keyfile_read(keys_path, &keys, &n_keys);
        if (rc != 0) {
            if (rc < 0) {
                fprintf(stderr, "lfacdec: cannot read %s\n", keys_path);
            } else {
                fprintf(stderr, "lfacdec: %s, line %d: expected <key_id hex> <key hex>\n",
                        keys_path, rc);
            }
            goto done;
        }
        /* Looked up by ID: a key is used only for the slots that name it. */
        for (k = 0; k < n_keys; k++) {
            lfac_reader_add_key(r, &keys[k]);
        }
        free(keys);
    } else if (protected_file) {
        fputs("lfacdec: the file is protected; give its keys with --keys\n", stderr);
        status = EXIT_REJECTED;
        goto done;
    }

    /* Program length. FOOT record 0x05 is authoritative when present.
     * Otherwise duration_ms governs, and the end can land only on a
     * 48-sample boundary (A.10, A.13). */
    if (h->duration_ms > UINT64_MAX / SAMPLES_PER_MS) {
        fputs("lfacdec: duration_ms is too large to decode\n", stderr);
        status = EXIT_REJECTED;
        goto done;
    }
    total = h->duration_ms * SAMPLES_PER_MS;
    st = lfac_reader_load_footer(r);
    if (st == LFAC_OK) {
        uint64_t ts;
        /* A value that could not belong to this file is not acted on: it
         * must not be longer than duration_ms allows, or shorter by a
         * millisecond or more (A.13: duration_ms is its ceiling). */
        if (lfac_reader_total_samples(r, &ts) && ts <= total && total - ts < SAMPLES_PER_MS) {
            total = ts;
        }
    } else if (st == LFAC_ERR_FOOTER_VOID) {
        fputs("lfacdec: the footer is void and is not used; duration_ms governs the length\n",
              stderr);
    } else {
        fprintf(stderr, "lfacdec: %s\n", lfac_status_str(st));
        goto done;
    }

    /* ---- what to decode ---- */

    if (chapter_list != NULL) {
        const size_t n_chapters = lfac_reader_chapter_count(r);
        const char *c = chapter_list;

        ranges = calloc(strlen(chapter_list) / 2 + 2, sizeof *ranges);
        if (ranges == NULL) {
            goto done;
        }
        while (*c != '\0') {
            char *endc;
            const unsigned long long idx = strtoull(c, &endc, 10);
            uint64_t from, to;

            if (endc == c || (*endc != ',' && *endc != '\0') || idx >= n_chapters) {
                fprintf(stderr, "lfacdec: --chapters takes chapter indices below %zu, "
                                "comma-separated\n", n_chapters);
                status = EXIT_REJECTED;
                goto done;
            }
            c = *endc == ',' ? endc + 1 : endc;
            /* Record k's span is [start_ms k, start_ms k+1), or to the
             * end of the program (A.7). */
            from = lfac_reader_chapter(r, idx)->start_ms * SAMPLES_PER_MS;
            to = idx + 1 < n_chapters
                     ? lfac_reader_chapter(r, idx + 1)->start_ms * SAMPLES_PER_MS : total;
            if (to > total) {
                to = total;
            }
            /* A.6: the packet that straddles the next chapter's start
             * belongs to the next chapter's key. Without that key this
             * chapter ends at the packet boundary before it, under 20 ms
             * early. */
            if (protected_file && idx + 1 < n_chapters &&
                !lfac_reader_holds_slot(r, lfac_reader_chapter_slot(r, idx + 1))) {
                const uint64_t cut = lfac_reader_chapter_first_packet(r, idx + 1) * FRAME;
                if (cut < to) {
                    fprintf(stderr, "lfacdec: chapter %llu ends %llu samples early: its last "
                                    "packet is under the next chapter's key\n",
                            idx, (unsigned long long)(to - cut));
                    to = cut;
                }
            }
            if (from < to) {
                ranges[n_ranges].first = from;
                ranges[n_ranges].count = to - from;
                n_ranges++;
            }
        }
    } else {
        if (start_ms >= h->duration_ms || start_ms * SAMPLES_PER_MS >= total) {
            fputs("lfacdec: --start is at or past the end of the program\n", stderr);
            status = EXIT_REJECTED;
            goto done;
        }
        first = start_ms * SAMPLES_PER_MS;
        end = total;
        if (have_duration && duration_ms < (total - first) / SAMPLES_PER_MS + 1 &&
            first + duration_ms * SAMPLES_PER_MS < total) {
            end = first + duration_ms * SAMPLES_PER_MS;
        }
        ranges = calloc(1, sizeof *ranges);
        if (ranges == NULL) {
            goto done;
        }
        ranges[0].first = first;
        ranges[0].count = end - first;
        n_ranges = 1;
    }
    for (ri = 0; ri < n_ranges; ri++) {
        count += ranges[ri].count;
    }

    /* Every packet that will be output needs its key. This is settled
     * before anything is written. */
    if (protected_file) {
        int missing = 0;
        for (ri = 0; ri < n_ranges; ri++) {
            const size_t ka = lfac_reader_packet_chapter(r, ranges[ri].first / FRAME);
            const size_t kb = lfac_reader_packet_chapter(
                r, (ranges[ri].first + ranges[ri].count - 1) / FRAME);
            for (k = ka; k <= kb; k++) {
                /* A chapter with no packets of its own needs no key here. */
                const int empty = k + 1 < lfac_reader_chapter_count(r) &&
                                  lfac_reader_chapter_first_packet(r, k + 1) ==
                                      lfac_reader_chapter_first_packet(r, k);
                if (!empty && !lfac_reader_holds_slot(r, lfac_reader_chapter_slot(r, k))) {
                    fprintf(stderr, "%s %zu", missing ? "," : "lfacdec: no key for chapter", k);
                    missing = 1;
                }
            }
        }
        if (missing) {
            fputs(". Decode the chapters whose keys are held with --chapters.\n", stderr);
            status = EXIT_REJECTED;
            goto done;
        }
    }

    if (!have_target) {
        target = channels == 1 ? DEFAULT_TARGET_LUFS_MONO : DEFAULT_TARGET_LUFS_STEREO;
    }
    if (want_gain && !plan_gain(r, &fs.src, target, ceiling, &gain)) {
        status = EXIT_REJECTED;
        goto done;
    }

    {
        const uint64_t bytes_per_sample = use_float ? 4 : 2;
        /* A WAV file holds its sizes in 32 bits. */
        if (count > (0xFFFFFFFFu - 44u) / (bytes_per_sample * (uint64_t)channels)) {
            fputs("lfacdec: the output would exceed the 4 GiB a WAV file can hold; "
                  "use --start and --duration to write it in parts\n", stderr);
            goto done;
        }
        out = fopen(out_path, "wb");
        if (out == NULL ||
            !write_wav_header(out, channels, use_float,
                              (unsigned long)(count * bytes_per_sample * (uint64_t)channels))) {
            fprintf(stderr, "lfacdec: cannot write %s\n", out_path);
            goto done;
        }
    }
    rng_state = seed;

    for (ri = 0; ri < n_ranges; ri++) {
        const uint64_t range_ms = ranges[ri].first / SAMPLES_PER_MS;
        const uint64_t range_end = written + ranges[ri].count;
        uint64_t s0;

        /* The seek: one entry, 12 bytes. It gives the record to start
         * reading at, and that record's timestamp, which is also its
         * sequence number times 20 (A.11). Nothing is walked from packet
         * 0, with or without keys. */
        st = lfac_reader_seek(r, range_ms, &sp);
        if (st != LFAC_OK) {
            fprintf(stderr, "lfacdec: cannot seek: %s\n", lfac_status_str(st));
            status = EXIT_REJECTED;
            goto done;
        }
        s0 = sp.sequence;
        st = lfac_packet_iter_open(r, sp.record_off, &it);
        if (st != LFAC_OK) {
            fputs("lfacdec: cannot start decoding\n", stderr);
            goto done;
        }
        if (protected_file) {
            /* A.11, seeks by a chapter-scoped client. If the key for the
             * chapter holding the decode-start packet is not held, walk
             * records forward to P(k) of the chapter the target is in,
             * and start there. The walk needs no key: length prefixes
             * are cleartext. The pre-roll is whatever is left. */
            const size_t kt = lfac_reader_packet_chapter(r, ranges[ri].first / FRAME);
            int all_held = 1;
            for (k = lfac_reader_packet_chapter(r, s0); k < kt; k++) {
                const int empty = lfac_reader_chapter_first_packet(r, k + 1) ==
                                  lfac_reader_chapter_first_packet(r, k);
                all_held &= empty || lfac_reader_holds_slot(r, lfac_reader_chapter_slot(r, k));
            }
            if (!all_held) {
                const uint64_t pk = lfac_reader_chapter_first_packet(r, kt);
                while (s0 < pk) {
                    const uint8_t *skip;
                    uint16_t skip_len;
                    st = lfac_packet_iter_next(it, &skip, &skip_len);
                    if (st != LFAC_OK) {
                        fprintf(stderr, "lfacdec: the payload ends before the program does "
                                        "(%s)\n", lfac_status_str(st));
                        status = EXIT_REJECTED;
                        goto done;
                    }
                    s0++;
                }
            }
        }
        /* Decoded output before the requested time is discarded: exactly
         * (t - t_start) x 48 samples per channel. There is no pre_skip
         * term, at any entry: the packager already made the priming
         * region inaudible, and media time 0 is the first decoded sample
         * (A.10). A range that starts between milliseconds, as a chapter
         * cut at a packet boundary can, is handled the same way. */
        discard = ranges[ri].first - s0 * FRAME;
        packet = 0;
        if (dec != NULL) {
            opus_decoder_destroy(dec);
        }
        dec = opus_decoder_create(48000, channels, &err);
        if (dec == NULL) {
            fputs("lfacdec: cannot start decoding\n", stderr);
            goto done;
        }

        while (written < range_end) {
            const uint8_t *payload;
            uint16_t plen;
            int n, s, c;
            size_t nbytes = 0;

            st = lfac_packet_iter_next(it, &payload, &plen);
            if (st != LFAC_OK) {
                fprintf(stderr, "lfacdec: the payload ends before the program does (%s)\n",
                        lfac_status_str(st));
                status = EXIT_REJECTED;
                goto done;
            }
            if (protected_file) {
                /* The key is chosen per packet from its sequence number,
                 * so it changes at every P(k) without this loop knowing. */
                memcpy(clear, payload, plen);
                st = lfac_reader_decrypt_packet(r, s0 + packet, clear, plen);
                if (st != LFAC_OK) {
                    fprintf(stderr, "lfacdec: packet %llu: %s\n",
                            (unsigned long long)(s0 + packet), lfac_status_str(st));
                    status = EXIT_REJECTED;
                    goto done;
                }
                payload = clear;
            }
            n = use_float ? opus_decode_float(dec, payload, plen, pcmf, MAX_FRAME, 0)
                          : opus_decode(dec, payload, plen, pcm16, MAX_FRAME, 0);
            /* Every record advances program time by exactly 20 ms. A
             * packet that decodes to anything else would shift every
             * timestamp after it, so it ends the decode (A.10). */
            if (n != FRAME) {
                fprintf(stderr, "lfacdec: packet %llu after the decode start is not one 20 ms "
                                "frame (%s)%s\n",
                        (unsigned long long)packet, n < 0 ? opus_strerror(n) : "wrong duration",
                        protected_file ? ". A wrong key gives this too." : "");
                status = EXIT_REJECTED;
                goto done;
            }
            packet++;

            for (s = 0; s < n && written < range_end; s++) {
                if (discard > 0) {
                    discard--;
                    continue;
                }
                for (c = 0; c < channels; c++) {
                    if (use_float) {
                        float v = pcmf[s * channels + c];
                        uint32_t bits;
                        if (gain.apply) {
                            v = (float)((double)v * gain.linear);
                        }
                        memcpy(&bits, &v, 4);
                        le32(outbuf + nbytes, bits);
                        nbytes += 4;
                    } else {
                        long q = pcm16[s * channels + c];
                        if (gain.apply) {
                            /* The gain is applied here, in the output
                             * stage, and not in the decode path. TPDF
                             * dither, one LSB peak to peak either side,
                             * whenever a non-unity gain is requantized to
                             * 16 bits, boost or cut. */
                            double v = (double)q * gain.linear + (uniform() - uniform());
                            q = (long)floor(v + 0.5);
                            if (q > 32767) {
                                q = 32767;
                                clipped++;
                            } else if (q < -32768) {
                                q = -32768;
                                clipped++;
                            }
                        }
                        le16(outbuf + nbytes, (unsigned)(q & 0xFFFF));
                        nbytes += 2;
                    }
                }
                written++;
            }
            if (nbytes > 0 && fwrite(outbuf, 1, nbytes, out) != nbytes) {
                fprintf(stderr, "lfacdec: cannot write %s\n", out_path);
                goto done;
            }
        }
        lfac_packet_iter_close(it);
        it = NULL;
    }
    if (clipped > 0) {
        fprintf(stderr, "gain: %llu samples clipped at full scale.\n",
                (unsigned long long)clipped);
    }
    status = 0;

done:
    if (out != NULL && fclose(out) != 0 && status == 0) {
        fprintf(stderr, "lfacdec: cannot write %s\n", out_path);
        status = EXIT_USAGE;
    }
    if (status != 0 && out != NULL) {
        remove(out_path); /* no partial output is left behind */
    }
    if (dec != NULL) {
        opus_decoder_destroy(dec);
    }
    lfac_packet_iter_close(it);
    free(ranges);
    lfac_reader_close(r);
    lfac_filesrc_close(&fs);
    return status;
}
