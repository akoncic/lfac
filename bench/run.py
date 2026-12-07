#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The benchmark harness.

    python bench/run.py --corpus <dir of FLAC> --build build/dev [--visqol <binary>]

For every title: decode and condition once, encode with every codec in the
matrix from that one conditioned file, measure sizes and performance, and
write bench/results/<run>.csv and bench/results/<run>.md.

It uses only the standard library, and the tools the build produced:
lfacenc, lfacpack, lfacdec, lfacinfo, bench_condition, bench_aac and
bench_oggmux. MP3 is LAME's command-line encoder. AAC and MP3 are decoded
with ffmpeg where a decode is needed.

What it does not do is in the summary it writes, and in bench/README.md.
"""

import argparse
import array
import concurrent.futures
import csv
import datetime
import json
import math
import os
import platform
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave

LFAC_VARIANTS = [("auto", []), ("12k", ["--narration-bitrate=12000"]),
                 ("16k", ["--narration-bitrate=16000"]), ("20k", ["--narration-bitrate=20000"]),
                 ("24k", ["--narration-bitrate=24000"])]
# 64, 96 and 128 are what platforms ship. 24, 32 and 48 were
# added to find the AAC-LC rate that scores what LFAC scores, which is the
# question a claim of "equal quality" turns on.
AAC_RATES = [24000, 32000, 48000, 64000, 96000, 128000]
MP3_RATES = [64, 128]
SEEKS_PER_TITLE = 20
EXCERPTS, EXCERPT_S = 30, 10
MUSIC_EXCERPTS = 6          # more, where a title has music or effects segments
ALIGN_MAX_LAG = 4800        # 100 ms: more than any of these codecs delays its output
SEED = 20261130


def run(cmd, **kw):
    p = subprocess.run(cmd, capture_output=True, **kw)
    if p.returncode != 0:
        raise RuntimeError("%s failed (%d): %s" % (os.path.basename(cmd[0]), p.returncode,
                                                   p.stderr.decode(errors="replace")[-600:]))
    return p


def timed(cmd):
    """Run a command and return (wall seconds, CPU seconds, peak RSS bytes
    or None). CPU and RSS come from the system's time(1)."""
    flag = "-l" if platform.system() == "Darwin" else "-v"
    t0 = time.perf_counter()
    p = subprocess.run(["/usr/bin/time", flag] + cmd, capture_output=True)
    wall = time.perf_counter() - t0
    if p.returncode != 0:
        raise RuntimeError("%s failed: %s" % (cmd[0], p.stderr.decode(errors="replace")[-600:]))
    cpu, rss = None, None
    for line in p.stderr.decode(errors="replace").splitlines():
        s = line.strip()
        if platform.system() == "Darwin":
            if s.endswith("maximum resident set size"):
                rss = int(s.split()[0])
            elif " user " in s and " sys" in s and " real " in s:
                parts = s.split()
                cpu = float(parts[2]) + float(parts[4])
        else:
            if s.startswith("Maximum resident set size"):
                rss = int(s.split()[-1]) * 1024
            elif s.startswith("User time"):
                cpu = (cpu or 0) + float(s.split()[-1])
            elif s.startswith("System time"):
                cpu = (cpu or 0) + float(s.split()[-1])
    return wall, cpu, rss


class Lfac:
    """Just enough of the container to measure it."""

    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        (self.flags, _, self.channels, self.pre_skip, self.duration_ms, self.seek_off,
         self.payload_off, self.footer_off, first) = struct.unpack_from("<HBBHQQQQQ", d, 6)
        self.sections = {}
        self.order = []
        off = first
        while True:
            tag, sflags, body_len = struct.unpack_from("<4sIQ", d, off)
            self.sections[tag] = (off + 16, body_len)
            self.order.append(tag)
            if tag == b"FOOT":
                break
            off += 16 + body_len + (-body_len % 8)
        body_off, body_len = self.sections[b"AUDI"]
        self.record_offs, self.plens = [], []
        o = body_off
        while o < body_off + body_len:
            n = struct.unpack_from("<H", d, o)[0]
            self.record_offs.append(o)
            self.plens.append(n)
            o += 2 + n
        self.pauses = []
        o, end = self.sections[b"FOOT"][0], len(d) - 30
        while o < end:
            rtag, _, rlen = struct.unpack_from("<BBI", d, o)
            if rtag == 0x06:
                count = struct.unpack_from("<I", d, o + 6 + 4)[0]
                self.pauses = [struct.unpack_from("<II", d, o + 14 + 8 * i) for i in range(count)]
            o += 6 + rlen

    def size(self, tag):
        return self.sections[tag][1] if tag in self.sections else 0


def manifest_for(wav, chapters, path):
    with open(path, "w") as f:
        json.dump({"manifest_version": 1, "audio": os.path.basename(wav),
                   "meta": {"title": "benchmark title"},
                   "chapters": [{"start": ms, "title": t, "depth": 0} for ms, t in chapters]}, f)


def chapters_for(names, starts_48k, duration_s, pattern):
    """Chapter starts in source milliseconds. With a pattern, a chapter
    starts wherever the pattern's first group changes from one input to
    the next. Without one, there is a chapter a minute, so that seeks and
    the chapter table are those of a book and not of a single track."""
    if pattern is None:
        return [(60000 * k, "Chapter %d" % (k + 1)) for k in range(max(1, int(duration_s // 60)))]
    out, last = [], None
    for name, start in zip(names, starts_48k):
        m = re.search(pattern, name)
        key = m.group(1) if m else name
        if key != last:
            # Chapter titles are numbered, not taken from the file names.
            out.append((0 if not out else start // 48, "Chapter %d" % (len(out) + 1)))
            last = key
    return out


def parallel(jobs, workers):
    """Run callables at once and return their results in order."""
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        return [f.result() for f in [ex.submit(j) for j in jobs]]


# ---- quality ------------------------------------------------

def write_wav(path, pcm, rate=48000, channels=1):
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)


def energy(pcm):
    """Sum of squares of 16-bit samples."""
    return sum(x * x for x in array.array("h", pcm))


def scaled(pcm, gain):
    """16-bit samples times a gain, rounded and kept in range."""
    return array.array("h", (max(-32768, min(32767, int(round(x * gain))))
                             for x in array.array("h", pcm))).tobytes()


def read_region(wav_path, start, count):
    """`count` frames of a 16-bit WAV from frame `start`, as bytes."""
    with wave.open(wav_path, "rb") as w:
        w.setpos(start)
        return w.readframes(count)


def decode_regions(cmd, regions, channels):
    """Run a decoder that writes raw 16-bit PCM at 48 kHz to stdout, and
    keep only the given (start, count) frame ranges. The whole decode goes
    past, and little more than one excerpt is held at a time. Ranges may
    overlap: seeded excerpts on a short title often do."""
    order = sorted(set(regions))
    out, width = {}, 2 * channels
    buf, buf_start = b"", 0            # decoded frames from buf_start on
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    for start, count in order:
        # Nothing before this range is needed again: ranges are in order.
        drop = start - buf_start
        if drop >= len(buf) // width:
            skip = (drop - len(buf) // width) * width
            buf, buf_start = b"", start
            while skip > 0:
                got = p.stdout.read(min(skip, 1 << 20))
                if not got:
                    break
                skip -= len(got)
        else:
            buf, buf_start = buf[drop * width:], start
        need = count * width - len(buf)
        if need > 0:
            buf += p.stdout.read(need)
        data = buf[:count * width]
        out[(start, count)] = data + bytes(count * width - len(data))
    p.stdout.close()
    p.wait()
    return out


def pick_excerpts(rng, duration_s, segments):
    """Seeded excerpt positions, in whole seconds. Thirty anywhere in the
    title, and a few more inside any music or effects segment, since those
    are scored with a different model and would otherwise be rare."""
    n = int(duration_s) - EXCERPT_S
    if n <= 0:
        return []
    starts = set(rng.sample(range(n), min(EXCERPTS, n)))
    music = [(s["start_ms"] // 1000, s["end_ms"] // 1000) for s in segments
             if s["class"] != "narration" and s["end_ms"] - s["start_ms"] >= 1000 * EXCERPT_S]
    spots = [t for a, b in music for t in range(a, min(b, int(duration_s)) - EXCERPT_S + 1)]
    starts |= set(rng.sample(spots, min(MUSIC_EXCERPTS, len(spots))))

    def mode(t):
        # Audio mode for an excerpt that touches a segment the profile
        # did not class as narration. Speech mode otherwise.
        for s in segments:
            if s["class"] != "narration" and t * 1000 < s["end_ms"] and \
                    (t + EXCERPT_S) * 1000 > s["start_ms"]:
                return "audio"
        return "speech"
    return [(t, mode(t)) for t in sorted(starts)]


class Visqol:
    """ViSQOL v3, either a local binary or the container bench/visqol
    builds. Speech mode takes 16 kHz and audio mode 48 kHz."""

    def __init__(self, spec, model_dir):
        self.docker = spec[len("docker:"):] if spec.startswith("docker:") else None
        self.binary = None if self.docker else spec
        self.model_dir = model_dir

    def version(self):
        if self.docker:
            p = subprocess.run(["docker", "run", "--rm", "--entrypoint", "cat", self.docker,
                                "/visqol/REVISION"], capture_output=True)
            return "google/visqol at %s, in %s" % (p.stdout.decode().strip()[:12], self.docker)
        return self.binary

    def score(self, directory, pairs, speech):
        """pairs: (reference, degraded) file names inside `directory`.
        Returns one MOS-LQO per pair, or None where ViSQOL gave none."""
        batch, results = os.path.join(directory, "batch.csv"), os.path.join(directory, "res.csv")
        root = "/w" if self.docker else directory
        with open(batch, "w") as f:
            f.write("reference,degraded\n")
            for ref, deg in pairs:
                f.write("%s/%s,%s/%s\n" % (root, ref, root, deg))
        flags = ["--batch_input_csv", root + "/batch.csv", "--results_csv", root + "/res.csv"]
        model = self.model_dir or "/visqol-model"
        if speech:
            flags += ["--use_speech_mode", "--similarity_to_quality_model",
                      model + "/lattice_tcditugenmeetpackhref_ls2_nl60_lr12_bs2048_learn.005_ep2400_train1_7_raw.tflite"]
        else:
            flags += ["--similarity_to_quality_model", model + "/libsvm_nu_svr_model.txt"]
        if os.path.exists(results):
            os.remove(results)
        cmd = (["docker", "run", "--rm", "-v", "%s:/w" % directory, self.docker]
               if self.docker else [self.binary]) + flags
        p = subprocess.run(cmd, capture_output=True)
        scores = {}
        if os.path.exists(results):
            with open(results) as f:
                for row in csv.DictReader(f):
                    try:
                        scores[os.path.basename(row["degraded"])] = float(row["moslqo"])
                    except (KeyError, ValueError):
                        pass
        if not scores:
            raise RuntimeError("ViSQOL gave no scores: %s" %
                               (p.stderr.decode(errors="replace")[-800:]))
        return [scores.get(deg) for _, deg in pairs]


def score_quality(visqol, d, wav, ch, duration_s, segments, codecs, lfacdec, pcmcmp, ffmpeg, rng):
    """codecs: list of (codec, variant, path). Returns one row per codec
    and mode, and notes on what was done."""
    excerpts = pick_excerpts(rng, duration_s, segments)
    if not excerpts:
        return [], ["The title is shorter than one excerpt: no quality scores."]
    q = os.path.join(d, "q")
    os.makedirs(q, exist_ok=True)
    n = EXCERPT_S * 48000
    regions = [(t * 48000, n) for t, _ in excerpts]
    refs = {t: read_region(wav, t * 48000, n) for t, _ in excerpts}
    rows, lags = [], {}

    def put(name, pcm, mode):
        # Speech mode wants 16 kHz. Reference and degraded are resampled
        # the same way, by the same tool.
        path = os.path.join(q, name)
        if mode == "audio" or ch != 1:
            write_wav(path, pcm, 48000, ch)
            return
        tmp = path + ".48k.wav"
        write_wav(tmp, pcm, 48000, ch)
        run([ffmpeg, "-v", "error", "-y", "-i", tmp, "-ar", "16000", path])
        os.remove(tmp)

    for t, mode in excerpts:
        put("ref-%06d.wav" % t, refs[t], mode)

    for codec, variant, path in codecs:
        tag = "%s-%s" % (codec, variant)
        if codec == "lfac":
            # Through the seek path, one excerpt at a time: exact, and it
            # is how a player would get there. Media time runs pre_skip
            # samples ahead of source time (A.10): source second t is at
            # media time t plus pre_skip / 48 ms.
            got = {}
            shift_ms = Lfac(path).pre_skip // 48
            for t, _ in excerpts:
                tmp = os.path.join(q, "x.wav")
                run([lfacdec, "--start", str(t * 1000 + shift_ms), "--duration",
                     str(EXCERPT_S * 1000), path, tmp])
                got[t] = read_region(tmp, 0, n)
                got[t] += bytes(2 * ch * n - len(got[t]))
            lag = 0
        else:
            # These decoders delay their output by a codec-dependent
            # amount. Find it once, on the first excerpt, and take every
            # excerpt that much later.
            dec = [ffmpeg, "-v", "error", "-i", path, "-f", "s16le", "-ac", str(ch), "-ar",
                   "48000", "-"]
            probe = decode_regions(dec, [regions[0]], ch)[regions[0]]
            a, b = os.path.join(q, "a.raw"), os.path.join(q, "b.raw")
            with open(a, "wb") as f:
                f.write(refs[excerpts[0][0]])
            with open(b, "wb") as f:
                f.write(probe)
            lag = json.loads(run([pcmcmp, a, b, str(ch), str(ALIGN_MAX_LAG)]).stdout)["best_lag"]
            shifted = [(max(0, s + lag), c) for s, c in regions]
            data = decode_regions(dec, shifted, ch)
            got = {t: data[r] for (t, _), r in zip(excerpts, shifted)}
        lags[tag] = lag
        # Loudness-match to the reference: one gain per codec, from the
        # level of all its excerpts together.
        ref_e = sum(energy(refs[t]) for t, _ in excerpts)
        deg_e = sum(energy(got[t]) for t, _ in excerpts)
        gain = math.sqrt(ref_e / deg_e) if deg_e else 1.0
        for t, mode in excerpts:
            put("%s-%06d.wav" % (tag, t), scaled(got[t], gain), mode)
        for mode in ("speech", "audio"):
            pairs = [("ref-%06d.wav" % t, "%s-%06d.wav" % (tag, t))
                     for t, m in excerpts if m == mode]
            if not pairs:
                continue
            scores = [x for x in visqol.score(q, pairs, mode == "speech") if x is not None]
            if scores:
                ordered = sorted(scores)
                rows.append({"codec": codec, "variant": variant, "mode": mode, "n": len(scores),
                             "mean": round(sum(scores) / len(scores), 3),
                             "median": round(ordered[len(ordered) // 2], 3),
                             "min": round(ordered[0], 3), "max": round(ordered[-1], 3),
                             "gain_db": round(20 * math.log10(gain), 2),
                             "lag_samples": lag})
        for t, _ in excerpts:
            os.remove(os.path.join(q, "%s-%06d.wav" % (tag, t)))
    shutil.rmtree(q, ignore_errors=True)
    return rows, ["%d excerpts of %d s per title, at seeded positions, the same for every "
                  "codec: %d in speech mode (16 kHz), %d in audio mode (48 kHz)." % (
                      len(excerpts), EXCERPT_S, sum(m == "speech" for _, m in excerpts),
                      sum(m == "audio" for _, m in excerpts))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--build", required=True)
    ap.add_argument("--visqol", help="a ViSQOL binary, or docker:<image> for the container "
                                     "bench/visqol builds")
    ap.add_argument("--visqol-model", help="the directory of ViSQOL's model files, for a "
                                           "local binary")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                 "results"))
    ap.add_argument("--keep", help="keep the working files in this directory")
    ap.add_argument("--as-book", action="store_true",
                    help="join every file in the corpus, in name order, into one title")
    ap.add_argument("--chapter-pattern",
                    help="with --as-book: a regular expression whose first group names the "
                         "chapter a file belongs to")
    ap.add_argument("--names", action="store_true",
                    help="put the corpus's file names in the results. By default titles are "
                         "numbered")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1))
    args = ap.parse_args()

    tools = os.path.join(args.build, "tools")
    bench = os.path.join(args.build, "bench")
    T = lambda n: os.path.join(tools, n)
    B = lambda n: os.path.join(bench, n)
    have_aac = os.path.exists(B("bench_aac"))
    lame = shutil.which("lame")
    ffmpeg = shutil.which("ffmpeg")
    corpus = os.path.expanduser(args.corpus)
    files = sorted(n for n in os.listdir(corpus) if n.lower().endswith((".flac", ".wav")))
    if not files:
        sys.exit("no FLAC or WAV files in %s" % corpus)
    titles = [files] if args.as_book else [[n] for n in files]

    work = args.keep or tempfile.mkdtemp(prefix="lfac-bench-")
    os.makedirs(work, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)
    run_id = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    rows, perf, profile, notes, versions, chapter_rows = [], [], [], [], {}, []
    quality_rows = []
    visqol = Visqol(args.visqol, args.visqol_model) if args.visqol else None
    if visqol:
        versions["visqol"] = visqol.version()
    pcmcmp = os.path.join(args.build, "tests", "tools", "pcmcmp")
    rng = random.Random(SEED)

    for ti, members in enumerate(titles):
        name = (members[0] if len(members) == 1 else os.path.basename(corpus.rstrip("/"))) \
            if args.names else "title-%d" % (ti + 1)
        d = os.path.join(work, "t%02d" % ti)
        os.makedirs(d, exist_ok=True)
        wav = os.path.join(d, "conditioned.wav")

        # 1 and 2: decode once, condition once. A source whose channels
        # are the same signal is mono.
        cond = json.loads(run([B("bench_condition"), "--fold-identical", wav] +
                              [os.path.join(corpus, n) for n in members]).stdout)
        folded = cond["identical_channels"] and cond["source_channels"] == 2
        duration_s = cond["frames_48k"] / 48000.0
        ch = cond["channels"]
        versions.update(libsoxr=cond["libsoxr"], libsndfile=cond["libsndfile"])
        ref_bytes = sum(os.path.getsize(os.path.join(corpus, n)) for n in members)

        def add(codec, variant, nbytes, **extra):
            row = {"title": name, "codec": codec, "variant": variant, "bytes": nbytes,
                   "kbps": round(nbytes * 8 / duration_s / 1000, 3), "duration_s":
                   round(duration_s, 3), "channels": ch}
            row.update(extra)
            rows.append(row)
            return row

        add("flac", "source", ref_bytes)

        # 3: the encode matrix, every codec from the one conditioned file.
        man = os.path.join(d, "manifest.json")
        chapters = chapters_for(members, cond["input_starts_48k"], duration_s,
                                args.chapter_pattern if args.as_book else None)
        manifest_for(wav, chapters, man)

        def lfac_job(variant, flags):
            def job():
                pi = os.path.join(d, "pi-" + variant)
                shutil.rmtree(pi, ignore_errors=True)
                os.makedirs(pi)
                rep = os.path.join(d, variant + ".report.json")
                out = os.path.join(d, variant + ".lfac")
                # The input is already normalized, identically for every
                # codec. The encode is timed. Packing what it emitted is
                # the writer alone, and quick.
                wall, cpu, _ = timed([T("lfacenc"), "--manifest", man, "--no-normalize",
                                      "--report=" + rep, "--emit-packaging-input", pi] + flags)
                run([T("lfacpack"), pi, out])
                ogg = None
                if os.path.exists(B("bench_oggmux")) and not variant.startswith("auto-"):
                    f_ = Lfac(out)
                    ogg = os.path.join(d, variant + ".opus")
                    run([B("bench_oggmux"), os.path.join(pi, "audio.pkts"), str(ch),
                         str(f_.pre_skip), ogg])
                shutil.rmtree(pi, ignore_errors=True)
                with open(rep) as f:
                    return variant, out, json.load(f), wall, cpu, ogg
            return job

        def aac_job(rate):
            def job():
                out = os.path.join(d, "aac-%d.aac" % rate)
                try:
                    return rate, out, json.loads(run([B("bench_aac"), wav, out,
                                                      str(rate)]).stdout)
                except RuntimeError as e:
                    # The encoder may refuse a rate for this sample rate
                    # and channel count. That is recorded, not fatal.
                    return rate, None, {"refused": str(e)[-200:]}
            return job

        def mp3_job(rate):
            def job():
                out = os.path.join(d, "mp3-%d.mp3" % rate)
                # CBR at the stated rate, the channel mode of the input,
                # and nothing else changed from LAME's defaults.
                run([lame, "--quiet", "--cbr", "-b", str(rate), "-m", "m" if ch == 1 else "j",
                     wav, out])
                return rate, out
            return job

        extra = [("auto-dtx", ["--dtx"]), ("auto-reset-auto", ["--chapter-reset=auto"]),
                 ("auto-reset-always", ["--chapter-reset=always"])]
        jobs = [lfac_job(v, f) for v, f in LFAC_VARIANTS + extra]
        jobs += [aac_job(r) for r in AAC_RATES] if have_aac else []
        jobs += [mp3_job(r) for r in MP3_RATES] if lame else []
        results = parallel(jobs, args.jobs)

        lfac_files = {}
        for res in results[:len(LFAC_VARIANTS) + len(extra)]:
            variant, out, report, wall, cpu, ogg = res
            versions.update(profile=report["profile"], **report["versions"])
            f_ = Lfac(out)
            payload = sum(f_.plens)
            if variant.startswith("auto-reset"):
                lfac_files[variant] = (out, f_, report, None)
                continue
            row = add("lfac", variant, os.path.getsize(out),
                      payload_kbps=round(payload * 8 / duration_s / 1000, 3),
                      framing_kbps=round(2 * len(f_.plens) * 8 / duration_s / 1000, 3),
                      container_overhead_bytes=os.path.getsize(out) - payload,
                      dtx_records=report["program"]["dtx_records"], records=len(f_.plens))
            lfac_files[variant] = (out, f_, report, row)
            if variant == "auto":
                perf.append({"title": name, "what": "lfacenc encode", "seconds": round(wall, 3),
                             "cpu_seconds": cpu, "x_realtime": round(duration_s / (cpu or wall),
                                                                     1)})
            if ogg:
                add("ogg-opus", variant, os.path.getsize(ogg), same_packets_as="lfac " + variant)
        other_files = []
        for res in results[len(LFAC_VARIANTS) + len(extra):]:
            if len(res) == 3:
                rate, out, info = res
                if out is None:
                    notes.append("libfdk-aac refused AAC-LC at %d kbps for this input." %
                                 (rate // 1000))
                    continue
                versions["libfdk_aac"] = info["libfdk_aac_encoder"]
                add("aac-lc", "%dk" % (rate // 1000), os.path.getsize(out),
                    delay_samples=info["delay_samples"])
                other_files.append(("aac-lc", "%dk" % (rate // 1000), out))
            else:
                rate, out = res
                add("mp3", "%dk" % rate, os.path.getsize(out))
                other_files.append(("mp3", "%dk" % rate, out))
        if lame:
            versions["lame"] = run([lame, "--version"]).stdout.decode().splitlines()[0]

        # Performance, on profile-auto.
        out, f_, report, _ = lfac_files["auto"]
        dec = os.path.join(d, "decoded.wav")
        wall, cpu, rss = timed([T("lfacdec"), out, dec])
        perf.append({"title": name, "what": "lfacdec decode", "seconds": round(wall, 3),
                     "cpu_seconds": cpu, "x_realtime": round(duration_s / (cpu or wall), 1),
                     "peak_rss_bytes": rss})
        if os.path.exists(dec):
            os.remove(dec)
        # Cold open: what a client reads before it can draw the title and
        # the chapter list. The header, each section's framing up to AUDI,
        # and the bodies of META and CHAP.
        ahead = f_.order[:f_.order.index(b"AUDI") + 1]
        minimal = 64 + 16 * len(ahead) + f_.size(b"META") + f_.size(b"CHAP")
        quantum = struct.unpack_from("<I", f_.data, f_.sections[b"SEEK"][0])[0]
        seek_predicted = 8 + 12 * (f_.duration_ms // quantum + 1)

        # Chapter-start behavior: what the encoder decided, and what
        # lfacconform's advisory rule measures with and without resets.
        conv = {}
        # The profile does not reset. The other two are A.10's rule and a
        # reset everywhere.
        for variant in ("auto", "auto-reset-auto", "auto-reset-always"):
            p = run([T("lfacconform"), lfac_files[variant][0]])
            line = [x for x in p.stdout.decode().splitlines()
                    if x.startswith("AUDI-CHAPTER-INDEPENDENT")]
            conv[variant] = " ".join(line[0].split()[2:]) if line else ""
        resets = report["chapters"]

        profile.append({
            "title": name, "source_rate": cond["source_rate"],
            "source_channels": cond["source_channels"], "identical_channels": folded,
            "inputs": len(members),
            "duration_s": round(duration_s, 2), "source_i_lufs": cond["i_lufs"],
            "source_tp_dbfs": cond["tp_dbfs"], "gain_db": cond["gain_db"],
            "shortfall_db": cond["shortfall_db"],
            "classes": {k: v["records"] for k, v in report["classes"].items()},
            "class_kbps": {k: v["kbps"] for k, v in report["classes"].items()},
            "pause_fraction": round(sum(dur for _, dur in f_.pauses) / f_.duration_ms, 4),
            "pauses": len(f_.pauses),
            "pause_stats": report["pauses"],
            # The profile has DTX off. These say what turning it on would do.
            "dtx_fraction": round(lfac_files["auto-dtx"][2]["program"]["dtx_records"] /
                                  len(f_.plens), 4),
            "kbps_auto": lfac_files["auto"][3]["kbps"],
            "kbps_dtx": lfac_files["auto-dtx"][3]["kbps"],
            "narration_kbps": report["classes"]["narration"]["kbps"],
            "stored_loudness": report["stored_loudness"],
            "cold_open_bytes": minimal, "core_bytes": f_.payload_off,
            "seek_bytes": f_.size(b"SEEK"), "seek_predicted": seek_predicted,
            "quantum_ms": quantum, "file_bytes": len(f_.data),
            "application": report["encoder"]["application"],
            "chapters": len(resets),
            "chapters_in_pause": sum(1 for c in resets[1:] if c["in_pause"]),
            "chapters_reset": sum(1 for c in resets if c["reset"]),
            "convergence": conv,
        })
        # Per chapter: the rate and the pause fraction. The spread across
        # chapters is the nearest thing one title has to a distribution.
        bounds = [c["media_ms"] for c in resets] + [f_.duration_ms]
        for k in range(len(resets)):
            a, b = bounds[k], bounds[k + 1]
            if b <= a:
                continue
            first, last = a // 20, min(len(f_.plens), -(-b // 20))
            nbytes = sum(f_.plens[first:last]) + 2 * (last - first)
            paused = sum(max(0, min(s + dur, b) - max(s, a)) for s, dur in f_.pauses)
            chapter_rows.append({"title": name, "chapter": k + 1, "minutes": round((b - a) / 6e4, 1),
                                 "kbps": round(nbytes * 8 / ((b - a) / 1000.0) / 1000, 2),
                                 "pause_fraction": round(paused / (b - a), 4),
                                 "in_pause": resets[k]["in_pause"], "reset": resets[k]["reset"]})

        # Seeks: bytes a client reads, and how long the tool takes.
        n_seeks = SEEKS_PER_TITLE * (10 if len(members) > 1 else 1)
        times = sorted(rng.randrange(0, f_.duration_ms) for _ in range(n_seeks))
        read_bytes, walls = [], []
        for lo in range(0, len(times), 50):
            part = times[lo:lo + 50]
            info = json.loads(run([T("lfacinfo"), "--json"] +
                                  sum((["--seek", str(t)] for t in part), []) + [out]).stdout)
            for t, sp in zip(part, info["seeks"]):
                target = t // 20
                end = f_.record_offs[target] + 2 + f_.plens[target]
                # One 12-byte entry, then one ranged read from the
                # decode-start record through the packet holding the time.
                read_bytes.append(12 + end - sp["record_off"])
        for t in times[:SEEKS_PER_TITLE]:
            w, _, _ = timed([T("lfacdec"), "--start", str(t), "--duration", "20", out, dec])
            walls.append(w)
        perf.append({"title": name, "what": "seek (%d seeded times)" % len(times),
                     "bytes_read_mean": round(sum(read_bytes) / len(read_bytes)),
                     "bytes_read_max": max(read_bytes),
                     "seconds": round(sum(walls) / len(walls), 4)})

        if visqol:
            codecs = [("lfac", v, lfac_files[v][0]) for v, _ in LFAC_VARIANTS]
            codecs += [(c, v, pth) for c, v, pth in other_files]
            q_rows, q_notes = score_quality(visqol, d, wav, ch, duration_s, report["segments"],
                                            codecs, T("lfacdec"), pcmcmp, ffmpeg,
                                            random.Random(SEED + ti))
            for r in q_rows:
                r["title"] = name
            quality_rows += q_rows
            notes += [n for n in q_notes if n not in notes]
        if not args.keep:
            shutil.rmtree(d, ignore_errors=True)

    # ---- output ----
    fields = ["title", "codec", "variant", "bytes", "kbps", "duration_s", "channels",
              "payload_kbps", "framing_kbps", "container_overhead_bytes", "dtx_records",
              "records", "same_packets_as", "delay_samples"]
    csv_path = os.path.join(args.out, run_id + ".csv")
    with open(csv_path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)
    with open(os.path.join(args.out, run_id + ".json"), "w") as f:
        json.dump({"run": run_id, "versions": versions, "profile": profile, "performance": perf,
                   "chapters": chapter_rows, "quality": quality_rows, "notes": notes, "machine": platform.platform(),
                   "have_aac": have_aac, "have_mp3": bool(lame), "visqol": bool(args.visqol),
                   "ffmpeg": bool(ffmpeg), "as_book": args.as_book, "jobs": args.jobs}, f, indent=1)
    write_summary(os.path.join(args.out, run_id + ".md"), run_id, rows, profile, perf, versions,
                  have_aac, bool(lame), bool(args.visqol), chapter_rows, quality_rows, notes)
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    print(csv_path)


def write_summary(path, run_id, rows, profile, perf, versions, have_aac, have_mp3, visqol,
                  chapter_rows=(), quality_rows=(), notes=()):
    total = lambda codec, variant, key="bytes": sum(r[key] for r in rows
                                                    if (r["codec"], r["variant"]) == (codec, variant))
    dur = sum(p["duration_s"] for p in profile)
    kbps = lambda codec, variant: total(codec, variant) * 8 / dur / 1000 if dur else 0
    out = []
    P = out.append
    P("# Benchmark run %s\n" % run_id)
    P("Generated by `bench/run.py`. The numbers are measurements. The reading of them is in "
      "`docs/benchmarks.md`.\n")
    P("## Corpus\n")
    P("%d titles, %.1f minutes in all.\n" % (len(profile), dur / 60))
    P("| Title | Files | Rate | Channels | Truly stereo | Duration | Loudness | True peak |")
    P("|---|---|---|---|---|---|---|---|")
    for p in profile:
        P("| %s | %d | %d Hz | %d | %s | %.1f min | %.1f LUFS | %.1f dBTP |" % (
            p["title"], p.get("inputs", 1), p["source_rate"], p["source_channels"],
            "no: identical channels" if p["identical_channels"] else
            ("yes" if p["source_channels"] == 2 else "mono"),
            p["duration_s"] / 60, p["source_i_lufs"], p["source_tp_dbfs"]))
    P("\nLoudness and true peak are of the program as conditioned to 48 kHz, before gain. "
      "Titles are numbered unless the run was given `--names`. Source and content type are "
      "not recorded in the files.\n")
    P("## Versions and settings\n")
    for k in sorted(versions):
        P("- %s: %s" % (k, versions[k]))
    P("- Resampler: libsoxr `SOXR_VHQ`, defaults otherwise, one thread")
    P("- Conditioning: 48 kHz, 16-bit, normalized toward -21 LUFS (mono) or -18 LUFS (stereo) "
      "under a -1 dBTP ceiling, no limiter, no dither")
    P("- AAC: `AOT_AAC_LC`, CBR, 48 kHz, afterburner on, bandwidth at the encoder's default, "
      "ADTS, no SBR, no PS")
    P("- MP3: LAME `--cbr -b <rate>`, mono for a mono input, defaults otherwise")
    P("- Ogg Opus: the LFAC packets unchanged, one page per second\n")
    P("## Size and rate, whole corpus\n")
    P("| Codec | Variant | Bytes | kbps | LFAC profile-auto is smaller by |")
    P("|---|---|---|---|---|")
    auto = kbps("lfac", "auto")
    seen = []
    for r in rows:
        key = (r["codec"], r["variant"])
        if key in seen:
            continue
        seen.append(key)
        k = kbps(*key)
        ratio = "" if key[0] in ("lfac", "ogg-opus") else "%.2fx" % (k / auto)
        P("| %s | %s | %d | %.2f | %s |" % (key[0], key[1], total(*key), k, ratio))
    P("")
    P("FLAC is the reference, not a competitor: its row is context.\n")
    P("## Per title, kbps\n")
    cols = [k for k in seen if k[0] != "flac"]
    P("| Title | " + " | ".join("%s %s" % k for k in cols) + " |")
    P("|---|" + "---|" * len(cols))
    for p in profile:
        cells = []
        for k in cols:
            r = [x for x in rows if x["title"] == p["title"] and (x["codec"], x["variant"]) == k]
            cells.append("%.1f" % r[0]["kbps"] if r else "")
        P("| %s | %s |" % (p["title"], " | ".join(cells)))
    P("")
    if quality_rows:
        P("## Quality: ViSQOL v3, MOS-LQO\n")
        for n in notes:
            P(n + "\n")
        P("Speech mode and audio mode are different models on different scales. They are "
          "reported apart and must not be pooled or compared with each other. These are "
          "estimates from a model, and no objective metric substitutes for listening tests "
          "at these bitrates.\n")
        for mode in ("speech", "audio"):
            sel = [r for r in quality_rows if r["mode"] == mode]
            if not sel:
                continue
            P("**%s mode**\n" % mode.capitalize())
            P("| Title | Codec | Variant | kbps | Excerpts | Mean | Median | Lowest | Highest |")
            P("|---|---|---|---|---|---|---|---|---|")
            for r in sel:
                k = [x["kbps"] for x in rows if (x["title"], x["codec"], x["variant"]) ==
                     (r["title"], r["codec"], r["variant"])]
                P("| %s | %s | %s | %.1f | %d | %.2f | %.2f | %.2f | %.2f |" % (
                    r["title"], r["codec"], r["variant"], k[0] if k else 0, r["n"], r["mean"],
                    r["median"], r["min"], r["max"]))
            P("")
    P("## The container's own cost\n")
    P("| Variant | LFAC bytes | Opus packet bytes | Container overhead | Framing kbps | "
      "Same packets in Ogg |")
    P("|---|---|---|---|---|---|")
    for variant, _ in LFAC_VARIANTS:
        lf = total("lfac", variant)
        over = total("lfac", variant, "container_overhead_bytes")
        frames = sum(r["framing_kbps"] * r["duration_s"] for r in rows
                     if (r["codec"], r["variant"]) == ("lfac", variant)) / dur
        P("| %s | %d | %d | %d (%.2f%%) | %.3f | %d |" % (
            variant, lf, lf - over, over, 100.0 * over / lf, frames, total("ogg-opus", variant)))
    P("\nA.10 predicts 0.8 kbps of record framing: 2 bytes per 20 ms.\n")
    P("## Profile behavior\n")
    P("| Title | Narration kbps | Application | Classes (records) | Pause fraction (record "
      "0x06) | DTX records, were it on | kbps as profiled, DTX off | kbps with DTX | DTX would save |")
    P("|---|---|---|---|---|---|---|---|---|")
    for p in profile:
        P("| %s | %s | %s | %s | %.1f%% (%d pauses) | %.1f%% | %.2f | %.2f | %.2f |" % (
            p["title"], p["narration_kbps"], p["application"],
            ", ".join("%s %d" % kv for kv in p["classes"].items() if kv[1]),
            100 * p["pause_fraction"], p["pauses"], 100 * p["dtx_fraction"], p["kbps_auto"],
            p["kbps_dtx"], p["kbps_auto"] - p["kbps_dtx"]))
    P("\nThe pause fraction is read from the pause map and not from DTX packets: libopus "
      "enters DTX only after a sustained run of inactive frames, so DTX under-reports pauses "
      "(A.10).\n")
    if chapter_rows:
        P("## Per chapter\n")
        ks = sorted(c["kbps"] for c in chapter_rows)
        ps = sorted(c["pause_fraction"] for c in chapter_rows)
        P("%d chapters. Rate: %.2f to %.2f kbps, median %.2f. Pause fraction: %.1f%% to "
          "%.1f%%, median %.1f%%.\n" % (len(ks), ks[0], ks[-1], ks[len(ks) // 2], 100 * ps[0],
                                       100 * ps[-1], 100 * ps[len(ps) // 2]))
        P("| Title | Chapter | Minutes | kbps | Pause fraction | Boundary in a pause | Reset |")
        P("|---|---|---|---|---|---|---|")
        for c in chapter_rows:
            P("| %s | %d | %.1f | %.2f | %.1f%% | %s | %s |" % (
                c["title"], c["chapter"], c["minutes"], c["kbps"], 100 * c["pause_fraction"],
                "yes" if c["in_pause"] else "no", "yes" if c["reset"] else "no"))
        P("")
    P("## Pauses and chapter starts\n")
    P("| Title | Noise floor | Threshold | Chapters | Boundaries in a pause | Resets |")
    P("|---|---|---|---|---|---|")
    for p in profile:
        ps = p.get("pause_stats", {})
        floor = ps.get("noise_floor_dbfs")
        P("| %s | %s | %s dBFS | %d | %d of %d | %d |" % (
            p["title"], "%.1f dBFS" % floor if floor is not None else "digital silence",
            ps.get("threshold_dbfs"), p.get("chapters", 0), p.get("chapters_in_pause", 0),
            max(0, p.get("chapters", 1) - 1), p.get("chapters_reset", 0)))
    P("\nThe noise floor is the 5th percentile of 20 ms frame level. The threshold is the "
      "larger of -50 dBFS and the floor plus 6 dB, and never above -40 dBFS.\n")
    P("`AUDI-CHAPTER-INDEPENDENT`, as `lfacconform` reports it, for three encodes of each "
      "title:\n")
    for p in profile:
        for variant, text in p.get("convergence", {}).items():
            P("- %s, %s: %s" % (p["title"], variant, text))
    P("")
    P("## Navigation and seek\n")
    P("| Title | File bytes | Cold open, minimal | Navigation core | SEEK body | SEEK predicted "
      "(A.11) | Quantum | Bytes per seek, mean | Bytes per seek, max |")
    P("|---|---|---|---|---|---|---|---|---|")
    for p in profile:
        s = next(x for x in perf if x["title"] == p["title"] and x["what"].startswith("seek"))
        P("| %s | %d | %d | %d | %d | %d | %d ms | %d | %d |" % (
            p["title"], p.get("file_bytes", 0), p["cold_open_bytes"], p["core_bytes"],
            p["seek_bytes"], p["seek_predicted"], p.get("quantum_ms", 2000),
            s["bytes_read_mean"], s["bytes_read_max"]))
    P("\n\"Cold open, minimal\" is the header, the section framings up to `AUDI`, and the "
      "bodies of `META` and `CHAP`: what a client reads to draw a title and a chapter list. "
      "The navigation core is everything ahead of `AUDI` (A.2).\n")
    P("## Performance\n")
    P("| Title | Encode, x realtime | Decode, x realtime | Decode peak RSS | Seek, process wall "
      "time |")
    P("|---|---|---|---|---|")
    for p in profile:
        g = lambda what: next(x for x in perf if x["title"] == p["title"]
                              and x["what"].startswith(what))
        e, d, s = g("lfacenc"), g("lfacdec"), g("seek")
        rss = d.get("peak_rss_bytes")
        P("| %s | %s | %s | %s | %.0f ms |" % (
            p["title"], e["x_realtime"], d["x_realtime"],
            "%.1f MB" % (rss / 1e6) if rss else "n/a", 1000 * s["seconds"]))
    P("\nOne run each, on the machine named in the JSON beside this file. Speeds are audio "
      "time over CPU time, so they are per core. The encodes of a title ran side by side, "
      "which can cost each some speed. The "
      "seek time is the wall time of a whole `lfacdec` process that seeks and decodes 20 ms, "
      "so it is mostly process start-up. It bounds the seek from above and is not a measure "
      "of it.\n")
    P("## Not measured in this run\n")
    if not visqol:
        P("- **Quality.** No ViSQOL binary was given, so there are no quality scores, in "
          "either mode. Every size comparison above is therefore a comparison of bitrates "
          "and says nothing about whether the codecs sound alike at those rates.")
    if not have_aac:
        P("- **AAC.** `bench_aac` was not built.")
    if not have_mp3:
        P("- **MP3.** LAME was not found.")
    P("- **HE-AAC.** Not in the matrix. HE-AAC v1 at 32 to 48 kbps "
      "is a stronger competitor than AAC-LC at those rates, and this run does not say how "
      "LFAC compares with it.")
    P("- **Listening tests.** No objective metric substitutes for them at these bitrates.")
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
