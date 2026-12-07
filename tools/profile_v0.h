/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * The encoding profile lfacenc applies.
 *
 * Every tunable number lfacenc uses lives here and nowhere else. They are
 * starting points. They have been checked on a small amount of material
 * and are not tuned. Every encoder report and benchmark result records
 * the profile name, so a change here must change PROFILE_NAME.
 * docs/design-notes.md has the reasons behind the choices that are not
 * obvious.
 *
 * Include after <opus.h> and <soxr.h>: the tables below use their
 * constants.
 */
#ifndef LFAC_TOOLS_PROFILE_V0_H
#define LFAC_TOOLS_PROFILE_V0_H

#define PROFILE_NAME "v0.3"

/* ---- Per-class encoder settings ---------------------------------------- */

typedef enum profile_class {
    CLASS_NARRATION = 0,
    CLASS_MIXED = 1,
    CLASS_MUSIC = 2,
    CLASS_COUNT = 3
} profile_class;

typedef struct profile_setting {
    const char *name;
    int signal;        /* OPUS_SET_SIGNAL */
    int force_mono;    /* narration is mono even in a stereo file */
    int max_bandwidth; /* OPUS_SET_MAX_BANDWIDTH */
    int bitrate;       /* bits per second, unconstrained VBR */
} profile_setting;

static const profile_setting PROFILE_SETTINGS[CLASS_COUNT] = {
    {"narration", OPUS_SIGNAL_VOICE, 1, OPUS_BANDWIDTH_SUPERWIDEBAND, 16000},
    {"mixed", OPUS_AUTO, 0, OPUS_BANDWIDTH_SUPERWIDEBAND, 28000},
    {"music", OPUS_SIGNAL_MUSIC, 0, OPUS_BANDWIDTH_FULLBAND, 56000},
};

#define PROFILE_COMPLEXITY 10

/*
 * DTX is off. With it on, the decoder fills a pause with comfort noise in
 * place of the recording's room tone, and the background can be heard to
 * cut in and out. In a small informal listening test that was audible in
 * most pauses with DTX on and in none with it off. DTX also leaves a
 * decoder that starts inside a pause with nothing to converge on (A.11).
 * It saved about 10 % of the size of the one book measured. lfacenc --dtx
 * turns it back on.
 */
#define PROFILE_DTX 0

/* ---- Resampling --------------------------------------------------------- */

/* libsoxr's "very high quality" recipe, with its default phase response
 * and passband. Recorded in every report. */
#define PROFILE_SOXR_RECIPE SOXR_VHQ
#define PROFILE_SOXR_RECIPE_NAME "SOXR_VHQ"

/* ---- Normalization ------------------------------------------------------ */

/*
 * The target depends on the channel count. Loudness is measured as
 * BS.1770 says, so a mono program is one channel, and it reads 3.01 LU
 * lower than the same sound in both channels of a stereo file. A player
 * sends mono to both speakers. So a mono file at -21 and a stereo file at
 * -18 play equally loud.
 */
#define PROFILE_TARGET_LUFS_STEREO (-18.0)
#define PROFILE_TARGET_LUFS_MONO (-21.0)
#define PROFILE_CEILING_DBTP (-1.0)

/* ---- Pause detection ---------------------------------------------------- */

/* A 20 ms frame is silent when its RMS is at or below the larger of this
 * and the noise floor plus the margin, and never above the cap. */
#define PAUSE_ABS_DBFS (-50.0)
#define PAUSE_FLOOR_MARGIN_DB 6.0
/*
 * The cap. The margin exists to follow a noisy recording's floor
 * a little way up. Without a cap, a program with no quiet passages has a
 * "floor" at its own level, every frame counts as silent, and every
 * chapter boundary looks like it is in a pause. With it, such a program
 * has no pauses and gets no resets, which is the safe way to be wrong
 * (A.10). The value is a starting point and is not tuned.
 */
#define PAUSE_THRESHOLD_CAP_DBFS (-40.0)
/* The noise floor is this percentile of frame RMS over the program, by
 * nearest rank. */
#define PAUSE_FLOOR_PERCENTILE 5
#define PAUSE_MIN_MS_DEFAULT 150
#define PAUSE_MIN_MS_LIMIT 200 /* A.13: so the map can answer the reset test */

/* ---- Chapter-start resets (A.10) --------------------------------------- */

/*
 * No reset by default. With DTX off, a chapter decoded cold from its
 * first packet was not told from continuous playback in a small informal
 * listening test, with a reset or without, and by A.15's measure the
 * reset did not speed convergence either. A.10 allows a reset in a pause, and lfacenc
 * --chapter-reset=auto still does one there.
 */
#define PROFILE_CHAPTER_RESET RESET_NEVER

/* A.10's nominal convergence window. It is a fixed value and not a
 * measured time (A.17). The reset span and the 200 ms floor both follow
 * from it. They matter only to a writer that resets. */
#define RESET_CONVERGENCE_MS 80
#define RESET_MARGIN_MS 60

/* ---- Footer and index defaults ----------------------------------------- */

#define WAVEFORM_INTERVAL 50 /* tenths of a second: one peak per 5 s (A.13) */
#define SEEK_QUANTUM_MS 2000 /* A.11's default; raised only to fit the 2 MiB core */

/* ---- Segment classification -------------------------------------------- */

/*
 * The heuristic, in full. It is two textbook features and a vote. It has
 * not been measured against labelled audio, and nothing here should be
 * read as a claim that it is accurate.
 *
 * The program is cut into windows of CLASSIFY_WINDOW_FRAMES 20 ms frames.
 * For each window:
 *
 *   dynamics  the share of frames whose energy is under
 *             CLASSIFY_LOW_ENERGY times the window's mean energy. Speech
 *             has gaps between syllables and words, so the share is high.
 *             Music is steadier.
 *   crossings the share of frames whose zero-crossing rate is over
 *             CLASSIFY_HIGH_ZCR times the window's mean rate. Speech
 *             alternates voiced sounds with noisy consonants, so the
 *             share is high.
 *
 * Both high: narration. Both low: music. One of each: mixed. A window
 * with fewer than CLASSIFY_MIN_ACTIVE frames above CLASSIFY_ACTIVE_DBFS
 * has too little signal to judge and takes its neighbor's class.
 *
 * A change of class takes effect only once CLASSIFY_HOLD_WINDOWS windows
 * in a row agree on it. That is the hysteresis, and it also makes every
 * segment at least that long.
 *
 * A band-energy ratio would be a natural third feature. It is not used:
 * with no labelled audio there is nothing to set a threshold against.
 */
#define CLASSIFY_WINDOW_FRAMES 50 /* 1 s */
#define CLASSIFY_LOW_ENERGY 0.5
#define CLASSIFY_HIGH_ZCR 1.5
#define CLASSIFY_DYNAMICS_MIN 0.20
#define CLASSIFY_CROSSINGS_MIN 0.10
#define CLASSIFY_ACTIVE_DBFS (-60.0)
#define CLASSIFY_MIN_ACTIVE 10
#define CLASSIFY_HOLD_WINDOWS 3

#endif /* LFAC_TOOLS_PROFILE_V0_H */
