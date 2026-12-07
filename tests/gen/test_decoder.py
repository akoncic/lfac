# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The audio payload and the decoder.

The packets are real Opus, checked in under tests/fixtures/packets/ and
made once by tests/tools/mkpackets.c against the pinned libopus.

lfacdec is compared with refdecode, a plain libopus decode that contains no
liblfac. Where a seek must start and how much it must discard are computed
here, from A.11's formulas in the Python writer, and handed to refdecode.
So the reader under test is never the source of its own expected answer.

Every PCM comparison is between two decodes on the same machine: float decode output is not known to be bit-identical across
architectures.
"""

import json
import os
import struct
import subprocess
import tempfile
import unittest

from lfacgen import rules, seek
from lfacgen.raw import Raw
from test_lfacgen import Parsed, protected_doc, records
from test_reader import CLEAN_EXITS, ENV, TOOLS, Files
from test_writer import plain

HELPERS = os.environ.get("LFAC_TEST_TOOLS_DIR")
PACKETS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fixtures", "packets")
NOW = rules.ALL

# What mkpackets reported when it made the fixtures. See the README beside
# them.
MONO = {"file": "speech-mono.pkts", "channels": 1, "records": 627, "pre_skip": 960,
        "total_samples": 600973, "duration_ms": 12521}
STEREO = {"file": "speech-stereo.pkts", "channels": 2, "records": 151, "pre_skip": 960,
          "total_samples": 144960, "duration_ms": 3020}

CHAPTERS = [(0, "Opening"), (2001, "Just after an entry"), (4000, "Exactly on an entry"),
            (9000, "Late")]


def packets(fx):
    with open(os.path.join(PACKETS, fx["file"]), "rb") as f:
        return f.read()


def speech(fx=MONO, exact_length=True, loudness=None, chapters=CHAPTERS, pre_skip=None):
    inp = plain()
    inp.files["audio.pkts"] = packets(fx)
    inp.doc["header"].update(channels=fx["channels"], duration_ms=fx["duration_ms"],
                             pre_skip=fx["pre_skip"] if pre_skip is None else pre_skip)
    inp.doc["chapters"] = [{"start_ms": s, "depth": 0, "title": t} for s, t in chapters
                           if s < fx["duration_ms"]]
    inp.doc["footer"] = {"total_samples": fx["total_samples"]} if exact_length else {}
    del inp.doc["meta"]["loudness"]
    if loudness is not None:
        inp.doc["meta"]["loudness"] = dict(zip(("i_lufs", "lra", "tp_dbfs"), loudness))
    return inp


def wav_data(path):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"RIFF" and data[8:16] == b"WAVEfmt "
    tag, channels, rate, _, _, bits = struct.unpack_from("<HHIIHH", data, 20)
    assert data[36:40] == b"data"
    size = struct.unpack_from("<I", data, 40)[0]
    assert size == len(data) - 44 and struct.unpack_from("<I", data, 4)[0] == 36 + size
    return {"tag": tag, "channels": channels, "rate": rate, "bits": bits}, data[44:]


class Bench:
    """A scratch directory with one LFAC file and its packets in it."""

    def __init__(self, inp, fx):
        self.dir = tempfile.TemporaryDirectory()
        self.fx = fx
        self.lfac = os.path.join(self.dir.name, "in.lfac")
        self.pkts = os.path.join(self.dir.name, "audio.pkts")
        self.data = inp.build()
        with open(self.lfac, "wb") as f:
            f.write(self.data)
        with open(self.pkts, "wb") as f:
            f.write(inp.files["audio.pkts"])
        self.n = 0

    def __del__(self):
        self.dir.cleanup()

    def dec(self, *flags):
        self.n += 1
        out = os.path.join(self.dir.name, "out%d.wav" % self.n)
        p = subprocess.run([os.path.join(TOOLS, "lfacdec"), *flags, self.lfac, out],
                           capture_output=True, env=ENV, timeout=120)
        return p, out

    def pcm(self, *flags):
        p, out = self.dec(*flags)
        assert p.returncode == 0, p.stderr.decode()
        return wav_data(out)[1]

    def ref(self, first_record, discard, count, *flags):
        p = subprocess.run([os.path.join(HELPERS, "refdecode"), self.pkts,
                            str(self.fx["channels"]), str(first_record), str(discard),
                            str(count), *flags], capture_output=True, timeout=120)
        assert p.returncode == 0, p.stderr.decode()
        return p.stdout

    def compare(self, a, b):
        pa, pb = (os.path.join(self.dir.name, n) for n in ("a.raw", "b.raw"))
        for path, data in ((pa, a), (pb, b)):
            with open(path, "wb") as f:
                f.write(data)
        p = subprocess.run([os.path.join(HELPERS, "pcmcmp"), pa, pb, str(self.fx["channels"])],
                           capture_output=True, timeout=120)
        assert p.returncode == 0, p.stderr.decode()
        return json.loads(p.stdout)


needs_tools = unittest.skipUnless(TOOLS and HELPERS,
                                  "LFAC_TOOLS_DIR and LFAC_TEST_TOOLS_DIR are not set")


@needs_tools
class WholeProgram(unittest.TestCase):
    def test_the_fixture_is_what_its_notes_say(self):
        for fx in (MONO, STEREO):
            body, n, o = packets(fx), 0, 0
            while o < len(body):
                o += 2 + struct.unpack_from("<H", body, o)[0]
                n += 1
            self.assertEqual((o, n), (len(body), fx["records"]))
            # (N - 1) x 960 < total_samples <= N x 960, and duration_ms is
            # its ceiling in milliseconds (A.13).
            self.assertTrue((n - 1) * 960 < fx["total_samples"] <= n * 960)
            self.assertEqual(fx["duration_ms"], -(-fx["total_samples"] // 48))

    def test_decode_matches_a_plain_libopus_decode(self):
        # Sample for sample.
        for fx in (MONO, STEREO):
            with self.subTest(fx["file"]):
                b = Bench(speech(fx), fx)
                p, out = b.dec()
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                fmt, data = wav_data(out)
                self.assertEqual(fmt, {"tag": 1, "channels": fx["channels"], "rate": 48000,
                                       "bits": 16})
                self.assertEqual(data, b.ref(0, 0, fx["total_samples"]))

    def test_length_is_total_samples_when_record_05_is_present(self):
        b = Bench(speech(), MONO)
        self.assertEqual(len(b.pcm()), 600973 * 2)
        # Not a whole number of milliseconds: 600 973 = 48 x 12 520 + 13.
        self.assertNotEqual(600973 % 48, 0)

    def test_length_is_duration_ms_when_it_is_absent(self):
        b = Bench(speech(exact_length=False), MONO)
        data = b.pcm()
        self.assertEqual(len(data), 12521 * 48 * 2)
        self.assertEqual(data, b.ref(0, 0, 12521 * 48))

    def test_float_output(self):
        b = Bench(speech(), MONO)
        p, out = b.dec("--float")
        fmt, data = wav_data(out)
        self.assertEqual(fmt, {"tag": 3, "channels": 1, "rate": 48000, "bits": 32})
        self.assertEqual(data, b.ref(0, 0, 600973, "--float"))

    def test_media_time_zero_is_the_first_decoded_sample(self):
        # A.10: decoders must not discard on the basis of pre_skip. The
        # output starts with the priming region, one record long here, and
        # the program begins at the second record.
        data = Bench(speech(), MONO).pcm("--duration", "40")
        first = struct.unpack("<960h", data[:1920])
        second = struct.unpack("<960h", data[1920:3840])
        self.assertLess(max(abs(s) for s in first[:400]), 10)
        self.assertGreater(max(abs(s) for s in second), 10000)
        # The priming region is not entirely silent in this fixture. The
        # synthetic program starts at full level with no fade, and the
        # codec smears that onset a little way back across the record
        # boundary. So the priming region is not required to be silent.
        self.assertGreater(max(abs(s) for s in first[864:]), 1000)


@needs_tools
class Seeking(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.b = Bench(speech(), MONO)
        cls.p = Parsed(cls.b.data)
        cls.offs = cls.p.packet_offsets()
        cls.entries = list(seek.entries(12521, 2000, [c[0] for c in CHAPTERS], cls.offs))
        cls.full = cls.b.pcm()

    def decode_start(self, t):
        """(record index, samples to discard) for a seek to t, from A.11."""
        i = t // 2000
        start_ms = i * 2000 + self.entries[i][1]
        return start_ms // 20, (t - start_ms) * 48

    def test_reference_equality(self):
        # Bit-identical to a fresh libopus decode from the same decode-start
        # packet with the same discard. This catches pre-roll and discard
        # errors.
        for t in (0, 1, 19, 20, 1999, 2000, 2001, 2500, 3999, 4000, 4001, 4019, 7777, 9000,
                  12000, 12520):
            with self.subTest(t=t):
                record, discard = self.decode_start(t)
                count = min(1500 * 48, 600973 - t * 48)
                got = self.b.pcm("--start", str(t), "--duration", "1500")
                self.assertEqual(len(got), count * 2)
                self.assertEqual(got, self.b.ref(record, discard, count))

    def test_the_cases_cover_both_clamps(self):
        # Entry 2 is at 4000 ms, where a chapter starts: no pre-roll at all.
        self.assertEqual(self.decode_start(4000), (200, 0))
        self.assertEqual(self.decode_start(2000), (96, 80 * 48))
        self.assertEqual(self.decode_start(0), (0, 0))
        # A time late in a quantum discards most of it.
        self.assertEqual(self.decode_start(3999), (96, (3999 - 1920) * 48))

    def test_position(self):
        # The seek output is aligned with the continuous decode.
        # Compared over t + 200 ms to t + 1 s, by which time both have
        # converged. The best cross-correlation lag must be zero and the
        # error at lag zero below -40 dB relative to the signal.
        # 6000, 8000 and 10000 are the cases that matter most: an entry's
        # nominal time in the middle of speech, with exactly the nominal
        # four packets of pre-roll and nothing more.
        for t in (500, 2000, 4000, 5000, 6000, 8000, 9000, 10000):
            with self.subTest(t=t):
                got = self.b.pcm("--start", str(t), "--duration", "1000")
                a = self.full[(t + 200) * 96:(t + 1000) * 96]
                bb = got[200 * 96:1000 * 96]
                # The window must hold audio, or the error has nothing to
                # be relative to.
                samples = struct.unpack("<%dh" % (len(a) // 2), a)
                self.assertGreater(sum(s * s for s in samples) / len(samples), 200 ** 2)
                out = self.b.compare(a, bb)
                self.assertEqual(out["best_lag"], 0)
                self.assertLess(out["err_db"], -40.0)

    def test_a_shifted_output_would_be_caught(self):
        # The position check has to be able to fail. One sample of offset
        # is enough to move the best lag.
        t = 5000
        a = self.full[(t + 200) * 96:(t + 1000) * 96]
        shifted = self.full[(t + 200) * 96 + 2:(t + 1000) * 96 + 2]
        out = self.b.compare(a, shifted)
        self.assertEqual(out["best_lag"], -1)
        self.assertGreater(out["err_db"], -40.0)

    def test_no_pre_skip_term(self):
        # A.10: seek discard has no pre_skip term, at any entry. The same
        # packets under a header that claims two records of priming decode
        # to the same samples at the same times.
        other = Bench(speech(pre_skip=1920), MONO)
        for t in (0, 2000, 5000):
            self.assertEqual(other.pcm("--start", str(t), "--duration", "300"),
                             self.b.pcm("--start", str(t), "--duration", "300"))

    def test_duration_is_clipped_to_the_program(self):
        got = self.b.pcm("--start", "12000", "--duration", "5000")
        count = 600973 - 12000 * 48
        self.assertEqual(len(got), count * 2)
        record, discard = self.decode_start(12000)
        self.assertEqual(got, self.b.ref(record, discard, count))

    def test_seek_agrees_with_the_continuous_decode_once_converged(self):
        # After a pause the decoder state has little to converge from, and
        # the two decodes become identical. Shown here from 2 s on.
        got = self.b.pcm("--start", "5000", "--duration", "3000")
        self.assertEqual(got[2000 * 96:], self.full[7000 * 96:8000 * 96])

    def test_start_at_or_past_the_end(self):
        for t in ("12521", "999999"):
            p, out = self.b.dec("--start", t)
            self.assertEqual(p.returncode, 2)
            self.assertFalse(os.path.exists(out))

    def test_a_seek_reads_nothing_before_its_decode_start(self):
        # The real seek path, not decode-and-discard from zero: no byte of AUDI before the decode-start record is
        # read.
        p = subprocess.run([os.path.join(TOOLS, "lfacinfo"), "--json", "--seek", "9000",
                            self.b.lfac], capture_output=True, env=ENV)
        record_off = json.loads(p.stdout)["seeks"][0]["record_off"]
        audi = self.p.section(b"AUDI")
        # Entry 4, nominal 8000 ms, serves a seek to 9000. Its nominal time
        # is in the chapter that starts at 4000, so D = 400 - 4 = 396. A
        # client holding every key decodes from there, across the chapter
        # that starts at 9000 (A.11).
        self.assertEqual(record_off, audi[3] + self.offs[396])
        self.assertGreater(record_off, audi[3] + 10000)
        got = self.b.pcm("--start", "9000", "--duration", "100")
        self.assertEqual(got, self.b.ref(396, (9000 - 7920) * 48, 4800))


@needs_tools
class Gain(unittest.TestCase):
    """The gain depends only on the numbers in META.loudness, so
    these files set those values by hand. The cases are stated
    against a target of -18 LUFS, so that target is given here: the
    fixture is mono, and the default for a mono file is -21."""

    def bench(self, i_lufs, tp_dbfs, lra=6.0):
        return Bench(speech(loudness=(i_lufs, lra, tp_dbfs)), MONO)

    def run_gain(self, b, *flags):
        p, out = b.dec("--duration", "3000", *flags)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        return wav_data(out)[1], p.stderr.decode()

    def samples(self, data):
        return struct.unpack("<%dh" % (len(data) // 2), data)

    def test_at_the_target_the_gain_is_zero_and_the_output_is_bit_exact(self):
        b = self.bench(-18.0, -3.0)
        data, msg = self.run_gain(b, "--apply-gain=-18")
        self.assertIn("+0.00 dB applied", msg)
        self.assertEqual(data, b.pcm("--duration", "3000"))

    def test_the_true_peak_guard_binds_a_boost(self):
        # Target -18, measured -24: +6 dB wanted. True peak -4 against a
        # ceiling of -1 leaves 3.
        b = self.bench(-24.0, -4.0)
        data, msg = self.run_gain(b, "--apply-gain=-18")
        self.assertIn("+3.00 dB applied, limited by the true-peak ceiling", msg)
        self.assertIn("+6.00 dB was requested", msg)
        plain_samples = self.samples(b.pcm("--duration", "3000"))
        g = 10 ** (3.0 / 20)
        got = self.samples(data)
        # Each sample is the scaled input plus dither of at most one LSB
        # either way, then rounded. The fixture's real peaks are near full
        # scale, whatever the hand-set tp_dbfs claims, so a boost clips
        # some of them. The tool says how many.
        self.assertTrue(all(abs(y - x * g) <= 1.5 or
                            (abs(x * g) > 32766 and abs(y) >= 32767)
                            for x, y in zip(plain_samples, got)))
        self.assertIn("samples clipped at full scale", msg)
        # And dither really was added: plain rounding would not give this.
        self.assertGreater(sum(1 for x, y in zip(plain_samples, got)
                               if y != int((x * g) // 1 + (1 if (x * g) % 1 >= 0.5 else 0))),
                           1000)

    def test_no_headroom_means_zero_gain_and_saying_so(self):
        b = self.bench(-24.0, 0.0)
        data, msg = self.run_gain(b, "--apply-gain=-18")
        self.assertIn("0.00 dB applied", msg)
        self.assertIn("no headroom", msg)
        self.assertEqual(data, b.pcm("--duration", "3000"))

    def test_no_loudness_key_fails_the_flag(self):
        b = Bench(speech(), MONO)
        p, out = b.dec("--apply-gain=-18")
        self.assertEqual(p.returncode, 2)
        self.assertIn("no loudness measurement", p.stderr.decode())
        self.assertFalse(os.path.exists(out))
        # Without the flag the same file decodes.
        self.assertEqual(b.dec()[0].returncode, 0)

    def test_same_seed_same_bytes(self):
        b = self.bench(-24.0, -4.0)
        one, _ = self.run_gain(b, "--apply-gain=-18", "--dither-seed", "7")
        two, _ = self.run_gain(b, "--apply-gain=-18", "--dither-seed", "7")
        other, _ = self.run_gain(b, "--apply-gain=-18", "--dither-seed", "8")
        default, _ = self.run_gain(b, "--apply-gain=-18")
        zero, _ = self.run_gain(b, "--apply-gain=-18", "--dither-seed", "0")
        self.assertEqual(one, two)
        self.assertNotEqual(one, other)
        self.assertEqual(default, zero)              # the seed defaults to 0

    def test_a_cut_is_not_limited(self):
        # Only a boost can clip, so only a boost is guarded.
        b = self.bench(-12.0, -0.1)
        data, msg = self.run_gain(b, "--apply-gain=-18")
        self.assertIn("-6.00 dB applied", msg)
        g = 10 ** (-6.0 / 20)
        self.assertTrue(all(abs(y - x * g) <= 1.5 for x, y in
                            zip(self.samples(b.pcm("--duration", "3000")), self.samples(data))))

    def test_the_default_target_follows_the_channel_count(self):
        # -21 LUFS for a mono file and -18 for a stereo one, so
        # both play equally loud over two speakers.
        b = self.bench(-21.0, -6.0)
        data, msg = self.run_gain(b, "--apply-gain")
        self.assertIn("+0.00 dB applied (target -21.0 LUFS", msg)
        self.assertEqual(data, b.pcm("--duration", "3000"))
        s = Bench(speech(STEREO, loudness=(-21.0, 6.0, -6.0)), STEREO)
        p, out = s.dec("--duration", "1000", "--apply-gain")
        self.assertIn("+3.00 dB applied (target -18.0 LUFS", p.stderr.decode())

    def test_target_and_ceiling_can_be_given(self):
        b = self.bench(-24.0, -4.0)
        _, msg = self.run_gain(b, "--apply-gain=-16")
        self.assertIn("+8.00 dB was requested", msg)
        self.assertIn("+3.00 dB applied", msg)
        _, msg = self.run_gain(b, "--apply-gain=-16", "--ceiling=-0.5")
        self.assertIn("+3.50 dB applied", msg)
        _, msg = self.run_gain(b, "--apply-gain=-23")
        self.assertIn("+1.00 dB applied (target -23.0 LUFS", msg)

    def test_float_output_gets_gain_and_no_dither(self):
        b = self.bench(-24.0, -4.0)
        plain_f = struct.unpack("<%df" % (3000 * 48), b.pcm("--float", "--duration", "3000"))
        a, _ = self.run_gain(b, "--apply-gain=-18", "--float", "--dither-seed", "1")
        c, _ = self.run_gain(b, "--apply-gain=-18", "--float", "--dither-seed", "2")
        self.assertEqual(a, c)
        g = 10 ** (3.0 / 20)
        got = struct.unpack("<%df" % (3000 * 48), a)
        self.assertTrue(all(abs(y - x * g) <= 1e-6 for x, y in zip(plain_f, got)))


def _first_payload(data):
    """Overwrite the start of one payload, keeping every record's length,
    so that nothing but the packet's own header changes. A one-byte packet
    replaces a one-byte (DTX) record."""
    def m(r):
        audi = r.section(b"AUDI")
        body, o = bytearray(audi.body), 0
        while True:
            plen = struct.unpack_from("<H", body, o)[0]
            if (plen == 1) if len(data) == 1 else (plen >= len(data)):
                body[o + 2:o + 2 + len(data)] = data
                break
            o += 2 + plen
        audi.body = bytes(body)
    return m


# Opus TOC bytes (RFC 6716, section 3.1). Config 1 is SILK narrowband
# 20 ms, config 0 is 10 ms, config 3 is 60 ms. The low two bits are the
# frame count code.
BAD_PACKETS = [
    ("a-60-ms-frame", b"\x18\x00\x00"),
    ("a-10-ms-frame", b"\x00\x00\x00"),
    ("a-40-ms-frame", b"\x10\x00\x00"),
    ("two-equal-frames", b"\x09\x00\x00"),          # code 1
    ("two-frames-of-different-size", b"\x0a\x01\x00\x00"),   # code 2
    ("three-frames-declared", b"\x0b\x03\x00\x00\x00"),      # code 3, count 3
    ("code-3-with-no-count-byte", b"\x0b"),
]


@needs_tools
class FrameDuration(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.base = speech().build()

    def conform(self, data, *flags):
        p = subprocess.run([os.path.join(TOOLS, "lfacconform"), "--json", *flags,
                            self.files.path(data)], capture_output=True, env=ENV)
        self.assertIn(p.returncode, CLEAN_EXITS, p.stderr.decode())
        return json.loads(p.stdout), p.returncode

    def test_real_packets_conform(self):
        out, code = self.conform(self.base)
        self.assertEqual((out["verdict"], code), ("conforming", 0))
        self.assertEqual(set(out["pass"]), NOW)
        self.assertEqual(out["rules_implemented"], len(NOW))

    def test_dtx_packets_are_one_20_ms_frame_too(self):
        # A.10: DTX packets are stored. They are one byte, the TOC alone.
        body, o, short = packets(MONO), 0, 0
        while o < len(body):
            n = struct.unpack_from("<H", body, o)[0]
            short += n <= 2
            o += 2 + n
        self.assertEqual(short, 32)

    def test_packets_that_are_not_one_20_ms_frame(self):
        for name, payload in BAD_PACKETS:
            with self.subTest(name):
                r = Raw(self.base)
                _first_payload(payload)(r)
                out, _ = self.conform(r.assemble())
                self.assertEqual({f["rule"] for f in out["fail"]}, {"AUDI-FRAME-DURATION"})
                # Only what needs this rule is held back (A.15).
                self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                                 rules.not_evaluated(["AUDI-FRAME-DURATION"], NOW))

    def test_the_decoder_stops_at_such_a_packet(self):
        # A 60 ms packet would shift every timestamp after it (A.10).
        r = Raw(self.base)
        _first_payload(b"\x18" + bytes(30))(r)
        with tempfile.TemporaryDirectory() as d:
            path, out = os.path.join(d, "x.lfac"), os.path.join(d, "x.wav")
            with open(path, "wb") as f:
                f.write(r.assemble())
            p = subprocess.run([os.path.join(TOOLS, "lfacdec"), path, out],
                               capture_output=True, env=ENV)
            self.assertEqual(p.returncode, 2)
            self.assertIn("not one 20 ms frame", p.stderr.decode())
            self.assertFalse(os.path.exists(out))

    def test_a_protected_file_is_incomplete_without_keys(self):
        # The payloads are ciphertext, so the rule cannot be evaluated, and
        # the verdict says the check was not complete (A.15).
        inp = speech()
        inp.doc = protected_doc(inp.doc)
        out, code = self.conform(inp.build())
        self.assertEqual(out["fail"], [])
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated([], NOW, encrypted_without_keys=True))
        self.assertEqual({n["rule"] for n in out["not_evaluated"]}, set(rules.NEEDS_KEYS) & NOW)
        self.assertEqual((out["verdict"], code), ("incomplete", 4))

    def test_the_decoder_needs_keys_for_a_protected_file(self):
        inp = speech()
        inp.doc = protected_doc(inp.doc)
        b = Bench(inp, MONO)
        p, out = b.dec()
        self.assertEqual(p.returncode, 2)
        self.assertIn("--keys", p.stderr.decode())
        self.assertFalse(os.path.exists(out))


@needs_tools
class DecoderOnDamagedFiles(unittest.TestCase):
    """lfacdec on truncated and corrupt files: a clean refusal or a clean
    decode, never a crash. Under the asan preset a bad read ends the tool
    with status 99."""

    def test_truncations_and_corruptions(self):
        import random
        rng = random.Random(4)
        data = speech(STEREO).build()
        p = Parsed(data)
        cases = [data[:cut] for cut in
                 sorted({0, 10, 63, 64, 80, p.section(b"SEEK")[3] + 3, p.section(b"AUDI")[1] + 8,
                         p.section(b"AUDI")[3] + 1, p.section(b"AUDI")[3] + 5000, p.foot[0],
                         len(data) - 31, len(data) - 1})]
        targets = set(range(64)) | set(range(p.section(b"SEEK")[1], p.section(b"AUDI")[3] + 40))
        targets |= set(range(p.foot[0], len(data)))
        targets |= set(rng.sample(range(p.section(b"AUDI")[3], p.foot[0]), 200))
        for at in sorted(targets):
            bad = bytearray(data)
            bad[at] ^= 0xFF
            cases.append(bytes(bad))
        with tempfile.TemporaryDirectory() as d:
            path, out = os.path.join(d, "x.lfac"), os.path.join(d, "x.wav")
            statuses = set()
            for i, case in enumerate(cases):
                with open(path, "wb") as f:
                    f.write(case)
                for flags in ((), ("--start", "1500", "--duration", "400")):
                    r = subprocess.run([os.path.join(TOOLS, "lfacdec"), *flags, path, out],
                                       capture_output=True, env=ENV, timeout=60)
                    self.assertIn(r.returncode, (0, 2), "case %d %s: status %d\n%s"
                                  % (i, flags, r.returncode, r.stderr.decode()[-1500:]))
                    statuses.add(r.returncode)
            self.assertEqual(statuses, {0, 2})       # both outcomes were exercised


if __name__ == "__main__":
    unittest.main()
