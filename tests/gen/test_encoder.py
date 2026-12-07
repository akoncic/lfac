# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The encoder and profile v0.

Every source here is synthetic (signals.py). The tests show that each
stage does what the profile says on signals whose properties are known in
advance. They say nothing about how profile v0 treats real audio: that is
what the benchmark is for (bench/README.md).

Where a test needs an expected value, it comes from the signal's
construction or from arithmetic done here, and not from lfacenc's own
report, unless the test says otherwise.
"""

import array
import json
import math
import os
import shutil
import struct
import subprocess
import tempfile
import unittest

import signals
from lfacgen import rules, writer
from test_lfacgen import Parsed
from test_reader import ENV, TOOLS
from test_decoder import HELPERS, wav_data

ENC = os.path.join(TOOLS, "lfacenc") if TOOLS else None
HAVE = bool(ENC and HELPERS and os.path.exists(ENC))
EBU_DIR = os.environ.get("LFAC_EBU_DIR") or os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "fixtures", "ebu")

needs_enc = unittest.skipUnless(
    HAVE, "lfacenc was not built (libsndfile, libsoxr and libebur128 are needed), "
          "or the tool directories are not set")


def tool(name, *args):
    return subprocess.run([os.path.join(TOOLS, name), *args], capture_output=True, env=ENV,
                          timeout=300)


def plens(body):
    out, o = [], 0
    while o < len(body):
        n = struct.unpack_from("<H", body, o)[0]
        out.append(body[o + 2:o + 2 + n])
        o += 2 + n
    assert o == len(body)
    return out


class Work:
    """One scratch directory for the module, with sources made on demand."""

    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="lfac-m5-")
        self.n = 0
        self.sources = {}

    def cleanup(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def source(self, name, make):
        """make() returns (rate, channel, ...). Written once per name."""
        if name not in self.sources:
            rate, *channels = make()
            path = os.path.join(self.dir, name + ".wav")
            n = signals.write_wav(path, rate, *channels)
            self.sources[name] = (path, rate, n, channels)
        return self.sources[name]

    def fresh(self, suffix=""):
        self.n += 1
        return os.path.join(self.dir, "r%04d%s" % (self.n, suffix))

    def manifest(self, audio, chapters=((0, "One", 0),), **extra):
        doc = {"manifest_version": 1, "audio": audio, "meta": {"title": "M5 test"},
               "chapters": [{"start": s, "title": t, "depth": d} for s, t, d in chapters]}
        doc.update(extra)
        path = self.fresh(".json")
        with open(path, "w", encoding="utf-8") as f:
            json.dump(doc, f)
        return path

    def encode(self, audio, *flags, chapters=((0, "One", 0),), **extra):
        """Returns (process, file bytes or None, report or None)."""
        m = self.manifest(audio, chapters, **extra)
        out, rep = self.fresh(".lfac"), self.fresh(".report")
        p = tool("lfacenc", "--manifest", m, "-o", out, "--report=" + rep, *flags)
        if p.returncode != 0:
            return p, None, None, out
        with open(out, "rb") as f:
            data = f.read()
        with open(rep, encoding="utf-8") as f:
            return p, data, json.load(f), out


W = None


def setUpModule():
    global W
    W = Work()


def tearDownModule():
    W.cleanup()


# Phrases of 2 s that end in 400 ms of room tone, after 500 ms of room
# tone. So in source time the pauses are [2100, 2500), [4100, 4500), ...
def speech_441():
    return W.source("speech441", lambda: (44100, signals.speech(12.301, 44100, start_quiet=0.5)))


def speech_48():
    return W.source("speech48", lambda: (48000, signals.speech(8.3, 48000, start_quiet=0.5)))


def chapter_starts(f):
    """start_ms of each CHAP record, read straight from the section (A.7)."""
    body = f.body(b"CHAP")
    out, o = [], 4
    for _ in range(struct.unpack_from("<I", body, 0)[0]):
        start, _, _, _, title_len = struct.unpack_from("<QIBBH", body, o)
        out.append(start)
        o += 16 + title_len
    assert o == len(body)
    return out


def stored_loudness(f):
    """META.loudness, read from the CBOR bytes: each value is a text key
    followed by a binary64 (A.5)."""
    meta = f.body(b"META")
    out = {}
    for key in (b"i_lufs", b"lra", b"tp_dbfs"):
        at = meta.index(bytes([0x60 + len(key)]) + key + b"\xfb") + len(key) + 2
        out[key.decode()] = struct.unpack_from(">d", meta, at)[0]
    return out


def conform(path):
    p = tool("lfacconform", "--json", path)
    assert p.returncode in (0, 1, 4), p.stderr.decode()
    return json.loads(p.stdout)


@needs_enc
class Packets(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = speech_441()
        cls.p, cls.data, cls.rep, cls.path = W.encode(cls.src[0])
        assert cls.p.returncode == 0, cls.p.stderr.decode()

    def test_the_file_conforms_and_every_packet_is_one_20_ms_frame(self):
        out = conform(self.path)
        self.assertEqual(out["verdict"], "conforming", out)
        self.assertIn("AUDI-FRAME-DURATION", out["pass"])
        self.assertEqual(set(out["pass"]), rules.ALL)

    def test_pre_skip_is_a_whole_number_of_records(self):
        f = Parsed(self.data)
        enc = self.rep["encoder"]
        self.assertEqual(f.pre_skip % 960, 0)
        self.assertGreater(f.pre_skip, 0)
        # The padding is derived from the lookahead the encoder reported.
        self.assertEqual(enc["head_pad"], (960 - enc["lookahead"] % 960) % 960)
        self.assertEqual(f.pre_skip, enc["head_pad"] + enc["lookahead"])

    def test_total_samples_for_a_44100_hz_source(self):
        f = Parsed(self.data)
        n = self.src[2]
        want = f.pre_skip + -(-n * 48000 // 44100)
        self.assertEqual(struct.unpack("<Q", f.record(0x05))[0], want)
        self.assertEqual(f.duration_ms, -(-want // 48))
        # And the decoder delivers exactly that many samples.
        out = W.fresh(".wav")
        self.assertEqual(tool("lfacdec", self.path, out).returncode, 0)
        self.assertEqual(len(wav_data(out)[1]) // 2, want)

    def test_the_ceiling_matters_for_this_length(self):
        # A length that 44 100 divides would not tell a ceiling from a
        # floor or a rounding.
        self.assertNotEqual(self.src[2] * 48000 % 44100, 0)

    def test_two_runs_give_the_same_bytes(self):
        _, again, _, _ = W.encode(self.src[0])
        self.assertEqual(again, self.data)

    def test_the_packaging_input_gives_the_same_file_from_both_writers(self):
        d = W.fresh()
        os.mkdir(d)
        m = W.manifest(self.src[0])
        p = tool("lfacenc", "--manifest", m, "--emit-packaging-input", d,
                 "--report=" + W.fresh())
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        out = W.fresh(".lfac")
        self.assertEqual(tool("lfacpack", d, out).returncode, 0)
        with open(out, "rb") as f:
            c_bytes = f.read()
        self.assertEqual(c_bytes, self.data)
        self.assertEqual(writer.build(d), self.data)


@needs_enc
class Dtx(unittest.TestCase):
    def test_dtx_packets_are_stored_not_dropped(self):
        # Speech with a 3 s gap of digital silence in the middle.
        def make():
            a = signals.speech(4.0, 48000)
            return (48000, a + array.array("d", [0.0] * (3 * 48000)) + a)
        src = W.source("gap", make)
        # The profile has DTX off. The format still has to carry
        # what an encoder with it on produces.
        p, data, rep, _ = W.encode(src[0], "--dtx")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        f = Parsed(data)
        packets = plens(f.body(b"AUDI"))
        dtx = sum(len(x) <= 2 for x in packets)
        self.assertGreater(dtx, 50)
        self.assertEqual(dtx, rep["program"]["dtx_records"])
        # Nothing was dropped: there is a record for every 20 ms.
        total = f.pre_skip + src[2]
        self.assertEqual(len(packets), -(-total // 960))


@needs_enc
class ChapterTimes(unittest.TestCase):
    def test_the_shift_and_its_one_exception(self):
        src = speech_48()
        chapters = ((0, "Part", 0), (0, "First", 1), (1, "One ms in", 1), (4250, "Second", 1),
                    (7000, "Third", 0))
        p, data, rep, path = W.encode(src[0], chapters=chapters)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        f = Parsed(data)
        shift = f.pre_skip // 48
        self.assertEqual(shift, 20)   # with libopus 1.6.1; the test below does not assume it
        got = chapter_starts(f)
        # A chapter at source time 0 stays at 0, including a first child
        # that shares its parent's start. Every other one moves.
        self.assertEqual(got, [0, 0, 1 + shift, 4250 + shift, 7000 + shift])


def burst_source(name, body_amp, burst_db):
    """A 1 kHz tone with one 10 ms louder burst of the same tone, in both
    channels of a stereo file. Stereo, so that the target is
    -18 LUFS: a mono program is normalized to -21. The right
    channel differs from the left in one sample, because two identical
    channels are a mono program.

    The burst is short so that it sets the peak without setting the
    loudness: a long one would lift the gate above the body of the tone.

    At 48 kHz a 1 kHz sine is sampled on its crests, so its true peak is
    its sample peak. The burst is ramped in and out so its edges add
    nothing above the crest.
    """
    def make():
        rate, secs = 48000, 8.0
        peak = 10 ** (burst_db / 20)
        out = array.array("d")
        for n in range(int(secs * rate)):
            t = n / rate
            amp = body_amp
            if 4.0 <= t < 4.01:
                ramp = min(1.0, (t - 4.0) / 0.003, (4.01 - t) / 0.003)
                amp = body_amp + (peak - body_amp) * 0.5 * (1 - math.cos(math.pi * ramp))
            out.append(amp * math.sin(2 * math.pi * 1000 * t))
        right = array.array("d", out)
        right[100] += 0.001
        return (rate, out, right)
    return W.source(name, make)


def measure(path):
    p = tool("lfacenc", "--measure", path)
    assert p.returncode == 0, p.stderr.decode()
    return json.loads(p.stdout)["loudness"]


def dumped_peak_db(path):
    with open(path, "rb") as f:
        raw = f.read()
    peak = max(abs(v) for v in struct.unpack("<%df" % (len(raw) // 4), raw))
    return 20 * math.log10(peak)


@needs_enc
class Normalization(unittest.TestCase):
    def encode(self, src, *flags):
        dump = W.fresh(".f32")
        p, data, rep, path = W.encode(src[0], "--dump-encoder-input=" + dump, *flags)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        return p, data, rep, path, dump

    def test_a_boost_stops_at_the_ceiling_and_says_so(self):
        # -28 LUFS with a true peak of -3 dBTP. The body
        # level that gives -28 LUFS is found by measuring, because the
        # burst and the gating both move it a little.
        amp = 10 ** (-25 / 20)
        for i in range(4):
            src = burst_source("boost%d" % i, amp, -3.0)
            got = measure(src[0])
            if abs(got["i_lufs"] + 28.0) < 0.02:
                break
            amp *= 10 ** ((-28.0 - got["i_lufs"]) / 20)
        self.assertAlmostEqual(got["i_lufs"], -28.0, delta=0.05)
        # The construction says -3.00. The meter must agree: this is the
        # one place the true-peak reading is checked without EBU files.
        self.assertAlmostEqual(got["tp_dbfs"], -3.0, delta=0.05)

        p, data, rep, path, dump = self.encode(src)
        norm = rep["normalize"]
        self.assertAlmostEqual(norm["gain_db"], 2.0, delta=0.06)       # not 10
        self.assertAlmostEqual(norm["shortfall_db"], 8.0, delta=0.1)
        self.assertRegex(p.stderr.decode(), r"ceiling binds.*misses -18\.0 LUFS by (7\.9|8\.0)\d dB")
        # The encoder's input, read back from what it was actually fed.
        # For this tone the sample peak is the true peak.
        peak = dumped_peak_db(dump)
        self.assertLessEqual(peak, -1.0 + 0.01)
        self.assertAlmostEqual(peak, -1.0, delta=0.06)

    def test_stored_loudness_is_what_the_file_decodes_to(self):
        src = burst_source("boost0", 10 ** (-25 / 20), -3.0)
        p, data, rep, path, _ = self.encode(src)
        stored = stored_loudness(Parsed(data))
        # Measure the decoded file again, from outside.
        out = W.fresh(".wav")
        self.assertEqual(tool("lfacdec", "--float", path, out).returncode, 0)
        again = measure(out)
        for key in ("i_lufs", "lra", "tp_dbfs"):
            self.assertAlmostEqual(stored[key], again[key], delta=0.02, msg=key)
        # It is the file's loudness, not the target, and not the input's.
        self.assertGreater(abs(stored["i_lufs"] - (-18.0)), 3.0)
        # tp_dbfs is reported, never gated: a lossy decode may overshoot.
        self.assertTrue(math.isfinite(stored["tp_dbfs"]))

    def test_a_source_over_the_ceiling_is_attenuated_with_no_boost_wanted(self):
        # About -18 LUFS already, but peaking at -0.2 dBTP.
        amp = 10 ** (-15 / 20)
        for i in range(4):
            src = burst_source("hot%d" % i, amp, -0.2)
            got = measure(src[0])
            if abs(got["i_lufs"] + 18.0) < 0.02:
                break
            amp *= 10 ** ((-18.0 - got["i_lufs"]) / 20)
        p, data, rep, path, dump = self.encode(src)
        self.assertAlmostEqual(rep["normalize"]["gain_db"], -0.8, delta=0.06)
        self.assertLessEqual(dumped_peak_db(dump), -1.0 + 0.01)

    def test_a_quiet_source_with_headroom_reaches_the_target(self):
        src = W.source("quiet", lambda: (48000, signals.tone(6.0, 48000, 1000, 10 ** (-30 / 20))))
        p, data, rep, path, dump = self.encode(src)
        # A mono program is normalized to -21 LUFS: it is measured as one
        # channel and played over two speakers.
        self.assertEqual(rep["normalize"]["target_lufs"], -21.0)
        want = -21.0 - rep["source"]["loudness"]["i_lufs"]
        self.assertAlmostEqual(rep["normalize"]["gain_db"], want, delta=0.001)
        self.assertEqual(rep["normalize"]["shortfall_db"], 0.0)
        self.assertNotIn("ceiling", p.stderr.decode())

    def test_mono_and_stereo_end_up_equally_loud_over_two_speakers(self):
        # The same tone, once as a mono file and once in both channels of
        # a stereo one. BS.1770 reads the stereo one 3.01 LU higher.
        tone = lambda: signals.tone(6.0, 48000, 1000, 10 ** (-30 / 20))
        mono = W.source("quiet", lambda: (48000, tone()))
        def truly_stereo():
            right = tone()
            right[100] += 0.001      # identical channels would be folded to mono
            return (48000, tone(), right)
        stereo = W.source("quiet-stereo", truly_stereo)
        _, _, rep_m, _, dump_m = self.encode(mono)
        _, _, rep_s, _, dump_s = self.encode(stereo)
        self.assertEqual((rep_m["normalize"]["target_lufs"], rep_s["normalize"]["target_lufs"]),
                         (-21.0, -18.0))
        self.assertAlmostEqual(rep_s["source"]["loudness"]["i_lufs"] -
                               rep_m["source"]["loudness"]["i_lufs"], 3.01, delta=0.02)
        # So both get the same gain, and each speaker carries the same
        # signal either way.
        self.assertAlmostEqual(rep_m["normalize"]["gain_db"], rep_s["normalize"]["gain_db"],
                               delta=0.02)
        self.assertAlmostEqual(dumped_peak_db(dump_m), dumped_peak_db(dump_s), delta=0.02)

    def test_no_normalize_leaves_the_samples_alone(self):
        src = W.source("quiet", lambda: (48000, signals.tone(6.0, 48000, 1000, 10 ** (-30 / 20))))
        p, data, rep, path, dump = self.encode(src, "--no-normalize")
        self.assertEqual(rep["normalize"]["gain_db"], 0.0)
        # 16-bit samples, read back as floats: the peak is exactly the
        # source's.
        want = round(10 ** (-30 / 20) * 32767) / 32768
        self.assertAlmostEqual(10 ** (dumped_peak_db(dump) / 20), want, delta=1e-7)


@needs_enc
class Meter(unittest.TestCase):
    """Sanity only. The acceptance criterion is the EBU class below."""

    def test_textbook_tones(self):
        # BS.1770: a 0 dBFS 997 Hz sine in one channel reads -3.01 LKFS.
        amp = 10 ** (-20 / 20)
        mono = W.source("t-mono", lambda: (48000, signals.tone(5.0, 48000, 997, amp)))
        got = measure(mono[0])
        self.assertAlmostEqual(got["i_lufs"], -23.01, delta=0.1)
        self.assertAlmostEqual(got["tp_dbfs"], -20.0, delta=0.1)
        self.assertAlmostEqual(got["lra"], 0.0, delta=0.1)

        def both():
            t = signals.tone(5.0, 48000, 997, amp)
            return (48000, t, t)
        got = measure(W.source("t-stereo", both)[0])
        # The same tone in both channels is 3.01 dB louder.
        self.assertAlmostEqual(got["i_lufs"], -20.0, delta=0.1)

    def test_a_44100_hz_source_is_measured_after_resampling(self):
        amp = 10 ** (-20 / 20)
        src = W.source("t-441", lambda: (44100, signals.tone(5.0, 44100, 997, amp)))
        got = measure(src[0])
        self.assertAlmostEqual(got["i_lufs"], -23.01, delta=0.1)
        self.assertAlmostEqual(got["tp_dbfs"], -20.0, delta=0.1)


# EBU Tech 3341 (loudness and true peak) and Tech 3342 (loudness range).
# The expected values are Table 1 of Tech 3341 (signals 1 to 8 and 15 to
# 23) and the table in section 4 of Tech 3342 (signals 1 to 6), checked
# against both documents. Each entry: file name prefix, key, expected value.
#
# The documents' own tolerances are tighter than the ones this project first set: 0.1 LU for
# loudness, +0.2 / -0.4 dB for true peak, 1 LU for loudness range. Both
# sets are checked.
EBU_EXPECTED = [
    ("seq-3341-1-16bit", "i_lufs", -23.0),
    ("seq-3341-2-16bit", "i_lufs", -33.0),
    ("seq-3341-3-16bit", "i_lufs", -23.0),
    ("seq-3341-4-16bit", "i_lufs", -23.0),
    ("seq-3341-5-16bit", "i_lufs", -23.0),
    ("seq-3341-6-5channels-16bit", "i_lufs", -23.0),
    ("seq-3341-6-6channels-WAVEEX-16bit", "i_lufs", -23.0),
    ("seq-3341-7_seq-3342-5-24bit", "i_lufs", -23.0),
    ("seq-3341-2011-8_seq-3342-6-24bit", "i_lufs", -23.0),
    ("seq-3341-15-24bit", "tp_dbfs", -6.0),
    ("seq-3341-16-24bit", "tp_dbfs", -6.0),
    ("seq-3341-17-24bit", "tp_dbfs", -6.0),
    ("seq-3341-18-24bit", "tp_dbfs", -6.0),
    ("seq-3341-19-24bit", "tp_dbfs", 3.0),
    ("seq-3341-20-24bit", "tp_dbfs", 0.0),
    ("seq-3341-21-24bit", "tp_dbfs", 0.0),
    ("seq-3341-22-24bit", "tp_dbfs", 0.0),
    ("seq-3341-23-24bit", "tp_dbfs", 0.0),
    ("seq-3342-1-16bit", "lra", 10.0),
    ("seq-3342-2-16bit", "lra", 5.0),
    ("seq-3342-3-16bit", "lra", 20.0),
    ("seq-3342-4-16bit", "lra", 15.0),
    ("seq-3341-7_seq-3342-5-24bit", "lra", 5.0),
    ("seq-3341-2011-8_seq-3342-6-24bit", "lra", 15.0),
]
# The project's own, looser tolerances.
EBU_TOLERANCE = {"i_lufs": 0.5, "lra": 1.0, "tp_dbfs": 0.5}
# The documents' own: (below, above).
EBU_PUBLISHED_TOLERANCE = {"i_lufs": (0.1, 0.1), "lra": (1.0, 1.0), "tp_dbfs": (0.4, 0.2)}


def ebu_files():
    if not os.path.isdir(EBU_DIR):
        return []
    return sorted(n for n in os.listdir(EBU_DIR) if n.lower().endswith(".wav"))


@needs_enc
class EbuConformanceSignals(unittest.TestCase):
    @unittest.skipUnless(ebu_files(),
                         "ACCEPTANCE CRITERION NOT RUN: no EBU Tech 3341/3342 signals in "
                         "tests/fixtures/ebu (or LFAC_EBU_DIR). See tests/fixtures/ebu/README.md")
    def test_published_values(self):
        names = ebu_files()
        covered = set()
        for prefix, key, want in EBU_EXPECTED:
            match = [n for n in names if n.startswith(prefix)]
            if not match:
                continue
            with self.subTest(signal=match[0], key=key):
                got = measure(os.path.join(EBU_DIR, match[0]))
                self.assertAlmostEqual(got[key], want, delta=EBU_TOLERANCE[key])
                below, above = EBU_PUBLISHED_TOLERANCE[key]
                self.assertTrue(want - below <= got[key] <= want + above, (got[key], want))
                covered.add(key)
        # Confirm the set covers all three before relying on it.
        self.assertEqual(covered, {"i_lufs", "lra", "tp_dbfs"})


@needs_enc
class Footer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = speech_48()
        cls.p, cls.data, cls.rep, cls.path = W.encode(cls.src[0], "--no-normalize")
        assert cls.p.returncode == 0, cls.p.stderr.decode()
        cls.f = Parsed(cls.data)

    def test_the_pause_map_is_present_ordered_and_where_the_pauses_are(self):
        body = self.f.record(0x06)
        min_pause, reserved, count = struct.unpack_from("<HHI", body, 0)
        self.assertEqual((min_pause, reserved), (150, 0))
        entries = [struct.unpack_from("<II", body, 8 + 8 * i) for i in range(count)]
        self.assertEqual(entries, sorted(entries))
        for (s, d), (s2, _) in zip(entries, entries[1:]):
            self.assertLessEqual(s + d, s2)
        self.assertTrue(all(d >= 150 for _, d in entries))
        # The signal's pauses, in source time, moved to media time. The
        # map works in whole 20 ms frames, so each edge may sit up to one
        # frame inside the true pause. The 50 ms gaps between syllables
        # are under the threshold and must not appear.
        shift = self.f.pre_skip // 48
        end = self.f.duration_ms
        want = [(0, 500 + shift)] + [(2100 + 2000 * k + shift, 400) for k in range(4)]
        self.assertEqual(len(entries), len(want), entries)
        for (s, d), (ws, wd) in zip(entries, want):
            we = min(ws + wd, end)   # the program ends inside the last pause
            self.assertTrue(ws <= s <= ws + 20, (s, ws))
            self.assertTrue(we - 20 <= s + d <= we, (s + d, we))

    def test_the_waveform_has_the_count_a13_requires_and_the_right_peaks(self):
        body = self.f.record(0x03)
        interval, count = struct.unpack_from("<HI", body, 0)
        self.assertEqual(interval, 50)
        self.assertEqual(count, -(-self.f.duration_ms // (interval * 100)))
        self.assertEqual(len(body), 6 + count)
        # Computed here from the source samples: the peak of each 5 s of
        # media time, with program sample q at media sample q + pre_skip.
        samples = [max(-32768, min(32767, int(round(v * 32767.0)))) for v in self.src[3][0]]
        span = interval * 4800
        want = []
        for n in range(count):
            lo, hi = n * span - self.f.pre_skip, (n + 1) * span - self.f.pre_skip
            peak = max((abs(v) for v in samples[max(lo, 0):max(hi, 0)]), default=0) / 32768.0
            want.append(min(255, int(math.floor(255 * peak + 0.5))))
        self.assertEqual(list(body[6:]), want)

    def test_both_footer_rules_pass(self):
        out = conform(self.path)
        self.assertIn("FOOT-PAUSEMAP-ORDER", out["pass"])
        self.assertIn("FOOT-WAVEFORM-COUNT", out["pass"])

    def test_min_pause_ms_can_be_set_but_not_past_200(self):
        p, data, rep, _ = W.encode(self.src[0], "--min-pause-ms=40")
        self.assertEqual(struct.unpack_from("<H", Parsed(data).record(0x06), 0)[0], 40)
        # Now the 50 ms gaps between syllables are long enough to appear.
        self.assertGreater(rep["pauses"]["count"], 10)
        self.assertEqual(W.encode(self.src[0], "--min-pause-ms=220")[0].returncode, 3)


@needs_enc
class Resets(unittest.TestCase):
    # Source time. The pause [4100, 4500) covers media [4120, 4520).
    # A chapter at source 4250 is media 4270, packet 213, which starts at
    # 4260. Its span is [4200, 4400): inside the pause.
    # A chapter at source 4150 is packet 208 at 4160, span [4100, 4300):
    # it starts 20 ms before the pause does.
    # A chapter at source 7000 is in the middle of a phrase.
    CHAPTERS = ((0, "Start", 0), (4150, "Touches the pause", 0), (4250, "In the pause", 0),
                (7000, "In speech", 0))

    @classmethod
    def setUpClass(cls):
        cls.src = speech_48()
        cls.runs = {}
        for mode in ("auto", "always", "never"):
            p, data, rep, path = W.encode(cls.src[0], "--chapter-reset=" + mode,
                                          chapters=cls.CHAPTERS)
            assert p.returncode == 0, p.stderr.decode()
            cls.runs[mode] = (data, rep, path)

    def chapters(self, mode):
        return self.runs[mode][1]["chapters"]

    def test_auto_resets_only_where_the_pause_covers_the_whole_span(self):
        got = self.chapters("auto")
        self.assertEqual([c["packet"] for c in got], [0, 208, 213, 351])
        self.assertEqual([c["in_pause"] for c in got], [False, False, True, False])
        self.assertEqual([c["reset"] for c in got], [False, False, True, False])

    def test_always_and_never(self):
        self.assertEqual([c["reset"] for c in self.chapters("always")],
                         [False, True, True, True])   # packet 0 needs none
        self.assertEqual([c["reset"] for c in self.chapters("never")], [False] * 4)

    def test_a_reset_changes_the_packets_from_that_one_on_and_not_before(self):
        never = plens(Parsed(self.runs["never"][0]).body(b"AUDI"))
        auto = plens(Parsed(self.runs["auto"][0]).body(b"AUDI"))
        self.assertEqual(len(never), len(auto))
        first = next(i for i, (a, b) in enumerate(zip(never, auto)) if a != b)
        self.assertEqual(first, 213)

    def test_the_default_is_never(self):
        # The profile stopped resetting by default.
        _, data, _, _ = W.encode(self.src[0], chapters=self.CHAPTERS)
        self.assertEqual(data, self.runs["never"][0])

    def test_every_variant_conforms_and_the_advisory_rule_reports(self):
        for mode, (_, _, path) in self.runs.items():
            with self.subTest(mode):
                out = conform(path)
                self.assertEqual(out["verdict"], "conforming")
                self.assertIn("AUDI-CHAPTER-INDEPENDENT", out["pass"])
        text = tool("lfacconform", self.runs["auto"][2]).stdout.decode()
        line = next(x for x in text.splitlines() if x.startswith("AUDI-CHAPTER-INDEPENDENT"))
        self.assertRegex(line, r"3 boundaries: converged at index")


@needs_enc
class Classes(unittest.TestCase):
    def test_speech_is_narration_and_the_file_is_voip(self):
        src = W.source("speech-only", lambda: (48000, signals.speech(8.0, 48000)))
        p, data, rep, _ = W.encode(src[0])
        self.assertEqual({s["class"] for s in rep["segments"]}, {"narration"})
        self.assertEqual(rep["encoder"]["application"], "voip")
        self.assertIsNotNone(rep["classes"]["narration"]["kbps"])   # reported, not gated

    def test_a_held_chord_is_music_and_the_file_is_audio(self):
        src = W.source("music", lambda: (48000, signals.music(8.0, 48000)))
        p, data, rep, _ = W.encode(src[0])
        self.assertEqual({s["class"] for s in rep["segments"]}, {"music"})
        self.assertEqual(rep["encoder"]["application"], "audio")

    def test_a_program_with_no_quiet_passages_has_no_pauses(self):
        # Why the pause threshold is capped. The chord's 5th-percentile "noise floor" is the chord
        # itself. Uncapped, floor plus 6 dB would sit above the program
        # and call all of it one pause, and every chapter would reset.
        src = W.source("music", lambda: (48000, signals.music(8.0, 48000)))
        p, data, rep, _ = W.encode(src[0], "--chapter-reset=auto",
                                   chapters=((0, "a", 0), (4000, "b", 0)))
        self.assertGreater(rep["pauses"]["noise_floor_dbfs"], -30.0)
        self.assertEqual(rep["pauses"]["threshold_dbfs"], -40.0)
        self.assertEqual(rep["pauses"]["count"], 0)
        self.assertEqual([c["reset"] for c in rep["chapters"]], [False, False])
        self.assertEqual(struct.unpack_from("<I", Parsed(data).record(0x06), 4)[0], 0)

    def test_settings_switch_at_a_segment_boundary(self):
        def make():
            return (48000, signals.speech(10.0, 48000) + signals.music(10.0, 48000))
        src = W.source("both", make)
        p, data, rep, path = W.encode(src[0])
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        segs = rep["segments"]
        self.assertEqual([s["class"] for s in segs], ["narration", "music"])
        self.assertAlmostEqual(segs[1]["start_ms"], 10000, delta=1000)
        # Every segment is at least the hold length.
        self.assertTrue(all(s["end_ms"] - s["start_ms"] >= 3000 for s in segs))
        self.assertEqual(rep["encoder"]["application"], "audio")
        # Bitrate follows the class: music packets are several times larger.
        k = rep["classes"]
        self.assertGreater(k["music"]["kbps"], 2 * k["narration"]["kbps"])
        self.assertEqual(conform(path)["verdict"], "conforming")

    def test_a_stereo_source_stays_stereo_and_narration_is_coded_mono(self):
        def make():
            a = signals.speech(6.0, 48000, seed=1)
            b = signals.speech(6.0, 48000, seed=2)
            return (48000, a, b)
        src = W.source("stereo-speech", make)
        p, data, rep, path = W.encode(src[0])
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        f = Parsed(data)
        self.assertEqual(f.channels, 2)
        self.assertEqual({s["class"] for s in rep["segments"]}, {"narration"})
        # The stereo flag is bit 2 of an Opus packet's first byte.
        self.assertTrue(all(not (pkt[0] & 0x04) for pkt in plens(f.body(b"AUDI"))))
        self.assertEqual(conform(path)["verdict"], "conforming")

    def test_identical_channels_are_a_mono_program(self):
        # Mono unless the source is truly stereo. A stereo
        # file whose channels are sample for sample the same is a mono
        # program in a stereo wrapper.
        def make():
            a = signals.speech(6.0, 48000, seed=1)
            return (48000, a, a)
        src = W.source("dual-mono", make)
        mono = W.source("dual-mono-as-mono", lambda: (48000, signals.speech(6.0, 48000, seed=1)))
        p, data, rep, path = W.encode(src[0])
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        self.assertEqual(Parsed(data).channels, 1)
        self.assertEqual((rep["source"]["channels"], rep["source"]["identical_channels"]),
                         (2, True))
        self.assertEqual(rep["normalize"]["target_lufs"], -21.0)
        # It is exactly what the mono file gives.
        _, mono_data, mono_rep, _ = W.encode(mono[0])
        self.assertEqual(data, mono_data)
        self.assertFalse(mono_rep["source"]["identical_channels"])
        # One differing sample makes it stereo: only exact identity counts.
        def nearly():
            a = signals.speech(6.0, 48000, seed=1)
            b = array.array("d", a)
            b[1000] += 0.01
            return (48000, a, b)
        p, data, rep, _ = W.encode(W.source("nearly-dual-mono", nearly)[0])
        self.assertEqual(Parsed(data).channels, 2)

    def test_the_benchmark_switches(self):
        src = W.source("speech-only", lambda: (48000, signals.speech(8.0, 48000)))
        _, _, base, _ = W.encode(src[0])
        _, _, low, _ = W.encode(src[0], "--narration-bitrate=12000")
        _, _, high, _ = W.encode(src[0], "--narration-bitrate=24000")
        k = lambda r: r["classes"]["narration"]["kbps"]
        self.assertLess(k(low), k(base))
        self.assertGreater(k(high), k(base))
        self.assertEqual(base["overrides"], {"narration_bps": 0, "dtx": False})
        self.assertEqual(low["overrides"]["narration_bps"], 12000)
        # The profile has DTX off, and then no record is a DTX record.
        def gap():
            a = signals.speech(4.0, 48000)
            return (48000, a + array.array("d", [0.0] * (3 * 48000)) + a)
        g = W.source("gap", gap)
        _, _, with_dtx, _ = W.encode(g[0], "--dtx")
        _, _, without, _ = W.encode(g[0])
        _, _, explicit, _ = W.encode(g[0], "--no-dtx")
        self.assertEqual(explicit["program"]["dtx_records"], 0)
        self.assertGreater(with_dtx["program"]["dtx_records"], 50)
        self.assertEqual(without["program"]["dtx_records"], 0)
        self.assertGreater(without["kbps"], with_dtx["kbps"])

    def test_stereo_music_is_coded_stereo(self):
        def make():
            return (48000, signals.music(6.0, 48000), signals.music(6.0, 48000, level=0.1))
        src = W.source("stereo-music", make)
        p, data, rep, path = W.encode(src[0])
        f = Parsed(data)
        self.assertEqual(f.channels, 2)
        self.assertTrue(any(pkt[0] & 0x04 for pkt in plens(f.body(b"AUDI"))))


@needs_enc
class Refusals(unittest.TestCase):
    def refused(self, status, *flags, audio=None, chapters=((0, "One", 0),), **extra):
        p, data, rep, out = W.encode(audio or speech_48()[0], *flags, chapters=chapters, **extra)
        self.assertEqual(p.returncode, status, p.stderr.decode())
        self.assertFalse(os.path.exists(out), "a refused run left a file behind")
        return p.stderr.decode()

    def test_manifest_errors(self):
        self.assertIn("unknown key", self.refused(2, colour="red"))
        self.assertIn("loudness is measured",
                      self.refused(2, meta={"loudness": {"i_lufs": -18.0, "lra": 1.0,
                                                         "tp_dbfs": -1.0}}))
        self.assertIn("chapters", self.refused(2, chapters=()))
        self.assertIn("manifest_version", self.refused(2, manifest_version=2))

    def test_what_the_packaging_input_rules_refuse(self):
        # These are judged where every packaging input is judged.
        self.assertIn("class", self.refused(2, chapters=((5, "Not at zero", 0),)))
        self.assertIn("class", self.refused(2, chapters=((0, "One", 0), (999999, "Past", 0))))
        self.assertIn("class", self.refused(2, meta={"no_such_key": 1}))

    def test_a_malformed_transcript(self):
        self.assertIn("granularity and spans", self.refused(2, transcript={}))

    def test_a_missing_source(self):
        self.refused(3, audio="/nonexistent/x.wav")

    def test_more_than_two_channels(self):
        def make():
            t = signals.tone(1.0, 48000, 440, 0.1)
            return (48000, t, t, t)
        self.assertIn("3 channels", self.refused(2, audio=W.source("three", make)[0]))

    def test_a_core_that_cannot_fit(self):
        chapters = [(0, "x" * 60000, 0)] + [(100 * i, "x" * 60000, 0) for i in range(1, 40)]
        self.assertIn("HDR-CORE-BOUND", self.refused(2, chapters=chapters))


@needs_enc
class Quantum(unittest.TestCase):
    def test_the_quantum_is_raised_when_that_is_what_fits_the_core(self):
        # Titles that fill the 2 MiB core to within a few bytes. A shorter
        # SEEK is then the difference between fitting and not. The exact
        # title length that tips it is found by search, since it depends
        # on META's size.
        src = speech_441()

        def run(extra):
            chapters = [(0, "x" * 63000, 0)] + [(100 * i, "x" * 63000, 0) for i in range(1, 33)]
            chapters.append((5000, "y" * extra, 0))
            p, data, rep, path = W.encode(src[0], chapters=chapters)
            return p, data, rep, path

        lo, hi = 0, 20000   # lo fits at the default quantum; hi is rejected
        self.assertEqual(run(lo)[2]["program"]["quantum_ms"], 2000)
        self.assertEqual(run(hi)[0].returncode, 2)
        while hi - lo > 1:
            mid = (lo + hi) // 2
            p, data, rep, path = run(mid)
            if p.returncode == 0 and rep["program"]["quantum_ms"] == 2000:
                lo = mid
            else:
                hi = mid
        p, data, rep, path = run(hi)
        self.assertEqual(p.returncode, 0, "no title length needs a raised quantum")
        self.assertGreater(rep["program"]["quantum_ms"], 2000)
        self.assertEqual(rep["program"]["quantum_ms"] % 20, 0)
        f = Parsed(data)
        self.assertEqual(f.seek_entries()[0], rep["program"]["quantum_ms"])
        self.assertLessEqual(f.payload_off, 2 * 1024 * 1024)
        self.assertEqual(conform(path)["verdict"], "conforming")


@needs_enc
class ResetDip(unittest.TestCase):
    """A.10 and A.17: the level at the start of a reset packet, on room
    tone. The test prints the numbers. Nothing here is
    gated: whether the dip is audible is a listening question."""

    def test_measure_and_report(self):
        src = W.source("room", lambda: (48000, signals.room_tone(4.0, 48000)))
        levels = {}
        for mode in ("always", "never"):
            p, data, rep, path = W.encode(src[0], "--chapter-reset=" + mode, "--no-normalize",
                                          chapters=((0, "a", 0), (1980, "b", 0)))
            self.assertEqual(p.returncode, 0, p.stderr.decode())
            self.assertEqual(rep["chapters"][1]["packet"], 100)
            out = W.fresh(".wav")
            self.assertEqual(tool("lfacdec", "--float", path, out).returncode, 0)
            raw = wav_data(out)[1]
            pcm = struct.unpack("<%df" % (len(raw) // 4), raw)

            def rms_db(lo, hi):
                e = sum(v * v for v in pcm[lo:hi]) / (hi - lo)
                return 10 * math.log10(e) if e > 0 else float("-inf")
            at = 100 * 960
            levels[mode] = {"before_20ms": rms_db(at - 960, at),
                            "first_6.5ms": rms_db(at, at + 312),
                            "rest_of_packet": rms_db(at + 312, at + 960),
                            "next_packet": rms_db(at + 960, at + 1920)}
        self.assertTrue(levels["always"]["before_20ms"] == levels["never"]["before_20ms"])
        if os.environ.get("LFAC_PRINT_MEASUREMENTS"):
            print("\nreset dip, dBFS RMS:", json.dumps(levels, indent=1))
