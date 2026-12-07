#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Build the files for a listening test from one book.

Three parts, each a set of trial folders holding blinded WAV files:

  A-quality      10 s of narration through each codec, MUSHRA style: an
                 open reference, and the codecs, a hidden copy of the
                 reference and a 3.5 kHz anchor under random names.
  B-reset        8 s of continuous playback through a chapter boundary,
                 from an encode that reset the encoder there and one that
                 did not. Can the reset be heard? (A.17 item 3)
  C-cold-start   the first 6 s of a chapter decoded cold from its first
                 packet, with and without a reset, against the same span
                 from a continuous decode. Can the cold start be heard?
                 (A.17 item 2)
  D-dtx          with --dtx-only: the passages of part B from the profile
                 encode and from one with DTX on, and a hidden reference.
                 Is the background in the silences steady?

Every codec is encoded from the one conditioned file, over the whole
book, and the excerpts are cut from the decodes. Nothing is encoded as
an excerpt: a codec's behavior depends on what came before.

The answer key is written to its own folder. The listener should not
open it before scoring.

The output is audio from the corpus. If the corpus is not yours to
redistribute, neither is this.

Standard library only. Uses the tools bench/run.py uses.
"""
import argparse
import array
import csv
import json
import math
import os
import random
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run as bench  # noqa: E402

SEED = 20261201
QUALITY_TRIALS, QUALITY_S = 8, 10
LFAC_ENCODES = [("auto", []), ("24k", ["--narration-bitrate=24000"]),
                ("reset-never", ["--chapter-reset=never"]),
                ("reset-always", ["--chapter-reset=always"]), ("dtx", ["--dtx"])]
AAC_RATES = [24000, 32000, 64000]
MP3_RATE = 64
ANCHOR_HZ = 3500          # the MUSHRA low anchor: the reference, low-passed
RESET_BEFORE_S, RESET_AFTER_S = 4, 4
COLD_S = 6
RUN_IN_S = 4              # a continuous decode starts this far ahead of what is kept
FADE = 480                # 10 ms, so a cut in mid-word does not click
LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ"


def faded(pcm, head=True, tail=True):
    a = array.array("h", pcm)
    n = min(FADE, len(a) // 2)
    for i in range(n):
        g = 0.5 - 0.5 * math.cos(math.pi * i / n)
        if head:
            a[i] = int(a[i] * g)
        if tail:
            a[-1 - i] = int(a[-1 - i] * g)
    return a.tobytes()


def packet_error_db(ref, x, packets):
    """Error of x against ref, per 20 ms packet, in dB relative to ref."""
    r, y = array.array("h", ref), array.array("h", x)
    out = []
    for k in range(packets):
        a, b = r[k * 960:(k + 1) * 960], y[k * 960:(k + 1) * 960]
        den = sum(v * v for v in a)
        num = sum((v - w) * (v - w) for v, w in zip(a, b))
        if num == 0:
            out.append("same")
        elif den == 0:
            out.append("inf")
        else:
            out.append("%.0f" % (10 * math.log10(num / den)))
    return " ".join(out)


def rms_dbfs(pcm):
    a = array.array("h", pcm)
    e = sum(v * v for v in a) / max(1, len(a))
    return round(10 * math.log10(e / 32768.0 ** 2), 1) if e else -120.0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--corpus", required=True, help="a directory of FLAC or WAV files: one book")
    ap.add_argument("--build", required=True)
    ap.add_argument("--chapter-pattern", required=True,
                    help="as bench/run.py: a chapter starts where group 1 changes")
    ap.add_argument("--work", required=True,
                    help="where the conditioned file and the encodes go. Kept, and reused "
                         "by a second run")
    ap.add_argument("--out", required=True,
                    help="where the trial folders go. The parts being built are replaced")
    ap.add_argument("--dtx-only", action="store_true",
                    help="build part D alone and leave the other parts as they are")
    ap.add_argument("--cold-only", action="store_true",
                    help="build part C alone, as C2-cold-start, and leave the other parts "
                         "as they are: for a second round after the profile changed")
    ap.add_argument("--force", action="store_true",
                    help="replace score sheets that already exist")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1))
    args = ap.parse_args()

    T = lambda n: os.path.join(args.build, "tools", n)
    B = lambda n: os.path.join(args.build, "bench", n)
    pcmcmp = os.path.join(args.build, "tests", "tools", "pcmcmp")
    lame, ffmpeg = shutil.which("lame"), shutil.which("ffmpeg")
    if not (lame and ffmpeg and os.path.exists(B("bench_aac"))):
        sys.exit("needs lame, ffmpeg and bench_aac: see bench/README.md")
    corpus = os.path.expanduser(args.corpus)
    members = sorted(n for n in os.listdir(corpus) if n.lower().endswith((".flac", ".wav")))
    d = args.work
    os.makedirs(d, exist_ok=True)
    rng = random.Random(SEED)

    # ---- condition and encode, once ----
    wav, cond_json = os.path.join(d, "conditioned.wav"), os.path.join(d, "conditioned.json")
    if not (os.path.exists(wav) and os.path.exists(cond_json)):
        out = bench.run([B("bench_condition"), "--fold-identical", wav] +
                        [os.path.join(corpus, n) for n in members]).stdout
        with open(cond_json, "wb") as f:
            f.write(out)
    with open(cond_json) as f:
        cond = json.load(f)
    ch = cond["channels"]
    if ch != 1:
        sys.exit("this script handles a mono program only")
    duration_s = cond["frames_48k"] / 48000.0
    man = os.path.join(d, "manifest.json")
    bench.manifest_for(wav, bench.chapters_for(members, cond["input_starts_48k"], duration_s,
                                               args.chapter_pattern), man)

    def lfac_job(variant, flags):
        def job():
            out, rep = os.path.join(d, variant + ".lfac"), os.path.join(d, variant + ".json")
            if not (os.path.exists(out) and os.path.exists(rep)):
                pi = os.path.join(d, "pi-" + variant)
                shutil.rmtree(pi, ignore_errors=True)
                os.makedirs(pi)
                bench.run([T("lfacenc"), "--manifest", man, "--no-normalize", "--report=" + rep,
                           "--emit-packaging-input", pi] + flags)
                bench.run([T("lfacpack"), pi, out + ".part"])
                os.replace(out + ".part", out)
                shutil.rmtree(pi, ignore_errors=True)
        return job

    def aac_job(rate):
        def job():
            out = os.path.join(d, "aac-%d.aac" % rate)
            if not os.path.exists(out):
                bench.run([B("bench_aac"), wav, out + ".part", str(rate)])
                os.replace(out + ".part", out)
        return job

    def mp3_job():
        out = os.path.join(d, "mp3-%d.mp3" % MP3_RATE)
        if not os.path.exists(out):
            bench.run([lame, "--quiet", "--cbr", "-b", str(MP3_RATE), "-m", "m", wav,
                       out + ".part"])
            os.replace(out + ".part", out)

    bench.parallel([lfac_job(v, f) for v, f in LFAC_ENCODES] + [aac_job(r) for r in AAC_RATES] +
                   [mp3_job], args.jobs)
    lfac = {v: os.path.join(d, v + ".lfac") for v, _ in LFAC_ENCODES}
    with open(os.path.join(d, "auto.json")) as f:
        report = json.load(f)
    pre_ms = bench.Lfac(lfac["auto"]).pre_skip // 48

    def lfac_cut(variant, media_ms, ms):
        """Through the seek path, as a player would get there."""
        tmp = os.path.join(d, "cut-%s.wav" % variant)
        bench.run([T("lfacdec"), "--start", str(media_ms), "--duration", str(ms), lfac[variant],
                   tmp])
        n = ms * 48
        pcm = bench.read_region(tmp, 0, n)
        os.remove(tmp)
        return pcm + bytes(2 * n - len(pcm))

    def continuous(variant, media_ms, ms):
        """The same span, from a decoder that has been running for RUN_IN_S."""
        lead = min(RUN_IN_S * 1000, media_ms)
        return lfac_cut(variant, media_ms - lead, lead + ms)[2 * 48 * lead:]

    refdecode = os.path.join(args.build, "tests", "tools", "refdecode")
    bodies = {}

    def cold(variant, media_ms, ms):
        """From a fresh decoder at the packet holding media_ms, with no
        pre-roll: what a client holding only this chapter's key gets
        (A.11). A seek does not do this in an unprotected file. Its index
        entry may start up to a quantum earlier, in the chapter before."""
        if variant not in bodies:
            f = bench.Lfac(lfac[variant])
            off, n = f.sections[b"AUDI"]
            bodies[variant] = os.path.join(d, variant + ".audi")
            with open(bodies[variant], "wb") as out:
                out.write(f.data[off:off + n])
        first = media_ms // 20
        pcm = bench.run([refdecode, bodies[variant], "1", str(first),
                         str(media_ms * 48 - first * 960), str(ms * 48)]).stdout
        return pcm + bytes(2 * 48 * ms - len(pcm))

    out_root = args.out
    cold_part = "C2-cold-start" if args.cold_only else "C-cold-start"
    making = (["D-dtx"] if args.dtx_only else [cold_part] if args.cold_only else
              ["A-quality", "B-reset", "C-cold-start"])
    for part in making:
        # A score sheet is somebody's hour of listening.
        if os.path.exists(os.path.join(out_root, "scores-%s.csv" % part)) and not args.force:
            sys.exit("scores-%s.csv exists in %s: move it, or pass --force" % (part, out_root))
        shutil.rmtree(os.path.join(out_root, part), ignore_errors=True)
    key_dir = os.path.join(out_root, "answer-key-do-not-open")
    os.makedirs(key_dir, exist_ok=True)
    key, sheets = [], {}
    starts, gains, lags = [], {}, {}

    def trial(part, name, reference, stimuli, **facts):
        """Write one trial folder: reference.wav and the stimuli under
        random letters. stimuli: (what, pcm)."""
        folder = os.path.join(out_root, part, name)
        os.makedirs(folder)
        if reference is not None:
            bench.write_wav(os.path.join(folder, "reference.wav"), reference)
        order = list(stimuli)
        rng.shuffle(order)
        for letter, (what, pcm) in zip(LETTERS, order):
            bench.write_wav(os.path.join(folder, letter + ".wav"), pcm)
            row = {"part": part, "trial": name, "file": letter, "is": what}
            row.update(facts)
            key.append(row)
            sheets.setdefault(part, []).append((name, letter))

    if not (args.dtx_only or args.cold_only):
        # ---- A: quality ----
        # Excerpts wholly inside narration, at seeded positions.
        def narration(t):
            return all(s["class"] == "narration" or t * 1000 >= s["end_ms"] or
                       (t + QUALITY_S) * 1000 <= s["start_ms"] for s in report["segments"])
        spots = [t for t in rng.sample(range(120, int(duration_s) - QUALITY_S - 120), 400)
                 if narration(t)]
        starts = sorted(spots[:QUALITY_TRIALS])
        n = QUALITY_S * 48000
        refs = {t: bench.read_region(wav, t * 48000, n) for t in starts}
        got = {"lfac-16k": {t: lfac_cut("auto", t * 1000 + pre_ms, QUALITY_S * 1000) for t in starts},
               "lfac-24k": {t: lfac_cut("24k", t * 1000 + pre_ms, QUALITY_S * 1000) for t in starts}}

        def other_job(tag, path):
            def job():
                # These decoders delay their output. Find the delay once, on
                # the first excerpt, and take every excerpt that much later.
                dec = [ffmpeg, "-v", "error", "-i", path, "-f", "s16le", "-ac", "1", "-ar", "48000",
                       "-"]
                regions = [(t * 48000, n) for t in starts]
                probe = bench.decode_regions(dec, [regions[0]], 1)[regions[0]]
                a, b = os.path.join(d, tag + ".a.raw"), os.path.join(d, tag + ".b.raw")
                with open(a, "wb") as f:
                    f.write(refs[starts[0]])
                with open(b, "wb") as f:
                    f.write(probe)
                lag = json.loads(bench.run([pcmcmp, a, b, "1",
                                            str(bench.ALIGN_MAX_LAG)]).stdout)["best_lag"]
                os.remove(a)
                os.remove(b)
                shifted = [(max(0, s + lag), c) for s, c in regions]
                data = bench.decode_regions(dec, shifted, 1)
                return tag, lag, {t: data[r] for t, r in zip(starts, shifted)}
            return job

        others = [("aac-lc-%dk" % (r // 1000), os.path.join(d, "aac-%d.aac" % r)) for r in AAC_RATES]
        others.append(("mp3-%dk" % MP3_RATE, os.path.join(d, "mp3-%d.mp3" % MP3_RATE)))
        for tag, lag, data in bench.parallel([other_job(t, p) for t, p in others], args.jobs):
            got[tag], lags[tag] = data, lag
        # The anchor: the reference through a sharp low-pass, by resampling
        # down and back.
        got["anchor-3.5k"] = {}
        for t in starts:
            a, b = os.path.join(d, "anchor-in.wav"), os.path.join(d, "anchor-out.wav")
            bench.write_wav(a, refs[t])
            bench.run([ffmpeg, "-v", "error", "-y", "-i", a, "-af",
                       "aresample=%d,aresample=48000" % (2 * ANCHOR_HZ), b])
            pcm = bench.read_region(b, 0, n)
            got["anchor-3.5k"][t] = pcm + bytes(2 * n - len(pcm))
            os.remove(a)
            os.remove(b)
        # One gain per codec, from all its excerpts, so nothing is preferred
        # for being louder.
        gains = {}
        ref_e = sum(bench.energy(refs[t]) for t in starts)
        for tag in got:
            e = sum(bench.energy(got[tag][t]) for t in starts)
            gains[tag] = math.sqrt(ref_e / e) if e else 1.0
        for i, t in enumerate(starts):
            stimuli = [("reference (hidden)", faded(refs[t]))]
            stimuli += [(tag, faded(bench.scaled(got[tag][t], gains[tag]))) for tag in sorted(got)]
            trial("A-quality", "trial-%02d" % (i + 1), faded(refs[t]), stimuli, source_second=t)

    # ---- B and C: chapter boundaries ----
    info = json.loads(bench.run([T("lfacinfo"), "--json", "--chapters", lfac["auto"]]).stdout)
    chap_ms = [c["start_ms"] for c in info["chapters"]["records"]]
    auto = report["chapters"]
    for k in range(1, len(chap_ms)) if not args.dtx_only else []:
        m = chap_ms[k]
        facts = {"chapter_index": k, "media_ms": m, "in_pause_by_A10": auto[k]["in_pause"],
                 "auto_would_reset": auto[k]["reset"]}
        src = (m - pre_ms) * 48      # the same instant in the conditioned source

        # B: continuous playback through the boundary.
        lead, span = RESET_BEFORE_S * 1000, (RESET_BEFORE_S + RESET_AFTER_S) * 1000
        ref = bench.read_region(wav, src - lead * 48, span * 48)
        a = continuous("reset-never", m - lead, span)
        b = continuous("reset-always", m - lead, span)
        if not args.cold_only:
            trial("B-reset", "boundary-%02d" % k, faded(ref),
                  [("no reset", faded(a)), ("reset at the boundary", faded(b))],
                  level_around_boundary_dbfs=rms_dbfs(
                      ref[2 * 48 * (lead - 100):2 * 48 * (lead + 100)]), **facts)

        # C: the chapter opened cold, at its first packet.
        ms = COLD_S * 1000
        cont_n = continuous("reset-never", m, ms)
        cont_a = continuous("reset-always", m, ms)
        cold_n = cold("reset-never", m, ms)
        cold_a = cold("reset-always", m, ms)
        trial(cold_part, "chapter-%02d" % k, faded(cont_n, head=False),
              [("continuous, no reset (hidden reference)", faded(cont_n, head=False)),
               ("cold start, no reset", faded(cold_n, head=False)),
               ("cold start, reset", faded(cold_a, head=False))],
              cold_no_reset_error_db_first_10_packets=packet_error_db(cont_n, cold_n, 10),
              cold_reset_error_db_first_10_packets=packet_error_db(cont_a, cold_a, 10),
              level_first_200ms_dbfs=rms_dbfs(cont_n[:2 * 48 * 200]), **facts)

    # ---- D: DTX on and off ----
    # The passages of part B, which hold a pause each, from the profile
    # encode, which has DTX off, and from the same profile with it on.
    for k in range(1, len(chap_ms)) if args.dtx_only else []:
        m = chap_ms[k]
        lead, span = RESET_BEFORE_S * 1000, (RESET_BEFORE_S + RESET_AFTER_S) * 1000
        ref = faded(bench.read_region(wav, (m - pre_ms - lead) * 48, span * 48))
        trial("D-dtx", "passage-%02d" % k, ref,
              [("reference (hidden)", ref), ("DTX on", faded(continuous("dtx", m - lead, span))),
               ("DTX off (the profile)", faded(continuous("auto", m - lead, span)))],
              chapter_index=k, media_ms=m)

    # ---- the key, the score sheets, the instructions ----
    suffix = "-" + making[0] if args.dtx_only or args.cold_only else ""
    fields = []
    for row in key:
        fields += [f for f in row if f not in fields]
    with open(os.path.join(key_dir, "KEY%s.csv" % suffix), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(key)
    with open(os.path.join(key_dir, "settings%s.json" % suffix), "w") as f:
        json.dump({"seed": SEED, "versions": report["versions"], "profile": report["profile"],
                   "gains_db": {t: round(20 * math.log10(g), 2) for t, g in gains.items()},
                   "decoder_lag_samples": lags, "conditioning": cond,
                   "quality_excerpt_source_seconds": starts}, f, indent=1)
    columns = {"A-quality": ["score_0_to_100", "notes"],
               "B-reset": ["glitch_near_4s_yes_no", "notes"],
               "C-cold-start": ["start_differs_0_none_1_slight_2_clear", "notes"],
               "D-dtx": ["silences_clicky_or_unsteady_yes_no", "notes"]}
    columns["C2-cold-start"] = columns["C-cold-start"]
    for part, rows in sheets.items():
        with open(os.path.join(out_root, "scores-%s.csv" % part), "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["trial", "file"] + columns[part])
            w.writerows(sorted(rows))
    with open(os.path.join(out_root, "README%s.txt" % suffix), "w") as f:
        f.write((INSTRUCTIONS_D if args.dtx_only else INSTRUCTIONS_C2 if args.cold_only
                 else INSTRUCTIONS) %
                {"q": len(starts), "b": len(chap_ms) - 1})
    print("wrote %s: %s, %d files" % (out_root, ", ".join(making), len(key)))


INSTRUCTIONS = """LFAC listening test
===================

Use headphones, in a quiet room. Set the volume once, on a reference file,
and leave it. Do not open the answer-key folder until you have scored
everything. Take breaks: A alone can take most of an hour.

All files are 48 kHz, 16-bit, mono. Any player that can loop a file and
switch between files will do.

A-quality (%(q)d trials)
----------------------
Each folder has reference.wav and eight lettered files, ten seconds each.
The lettered files are the same passage through different codecs. One of
them is the reference again, and one is a deliberately poor version.

Score each lettered file from 0 to 100 against the reference, in
scores-A-quality.csv:

  80-100  excellent: cannot tell it from the reference
  60-80   good: a difference, not annoying
  40-60   fair
  20-40   poor
  0-20    bad

Give at least one file in each trial 100. Listen for the voice more than
for the room: sibilants (s, sh), breaths, the tails of words, and whether
the voice sounds dull or thin.

B-reset (%(b)d trials)
--------------------
Each folder has reference.wav and two lettered files, eight seconds each.
A chapter begins exactly at the four-second mark. The two files are the
same passage from two encodes. In one the encoder was reset at the chapter
start, which may leave a dip or a tick there.

For each lettered file, write yes or no in scores-B-reset.csv: is there
anything wrong within half a second of the four-second mark that is not
in the reference? If you hear nothing in either, write no for both.

C-cold-start (%(b)d trials)
-------------------------
Each folder has reference.wav and three lettered files, six seconds each:
the opening of a chapter. The reference is ordinary playback that ran on
into the chapter. Two of the lettered files are what a player produces
when it starts at the chapter cold. One is the reference again.

Only the first second matters. For each lettered file, write in
scores-C-cold-start.csv: 0 if the opening sounds the same as the
reference, 1 if it is slightly different, 2 if it is clearly wrong.

Afterwards
----------
answer-key-do-not-open/KEY.csv says what every file is. For B and C it
also says whether the chapter boundary is in a pause by the format's own
test, and for C how far the cold decode was from the continuous one,
packet by packet.

One listener is one data point. Results from this test can show that a
difference is audible to you. They cannot show that nobody can hear one.

The audio is from the recording the test was built from. If that is not
yours to pass on, neither are these files.
"""

INSTRUCTIONS_D = """LFAC listening test, part D: silences
=====================================

D-dtx (%(b)d trials)
------------------
Each folder has reference.wav and three lettered files, eight seconds
each. They are the passages of part B. Two of the lettered files are the
same passage from two encodes that differ in one setting. One is the
reference again.

Listen to the pauses, not the voice. For each lettered file, write yes or
no in scores-D-dtx.csv: does the background in the pauses click, cut in
and out, or change level in a way the reference does not?

answer-key-do-not-open/KEY-D-dtx.csv says which file is which. Do not
open it before scoring.
"""

INSTRUCTIONS_C2 = """LFAC listening test, part C again
=================================

C2-cold-start (%(b)d trials)
--------------------------
Part C once more, from encodes made with the current profile. Each folder
has reference.wav and three lettered files, six seconds each: the opening
of a chapter. The reference is ordinary playback that ran on into the
chapter. Two of the lettered files are what a player produces when it
starts at the chapter cold. One is the reference again. The letters are
not those of the first round.

Only the first second matters. For each lettered file, write in
scores-C2-cold-start.csv: 0 if the opening sounds the same as the
reference, 1 if it is slightly different, 2 if it is clearly wrong.

answer-key-do-not-open/KEY-C2-cold-start.csv says which file is which. Do
not open it before scoring.
"""


if __name__ == "__main__":
    main()
