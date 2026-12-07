# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The C writer against the Python writer.

Three things are checked here.

Byte identity. Both writers are given the same packaging input and must
produce the same file. The C writer derives the CHAP and SEEK bodies
itself, so whole files are compared with nothing handed over.

Rejection agreement. Both writers are given the same bad inputs and must
refuse exactly the same ones (docs/packaging-input.md).

The META conformance rules, each with an invalid file.
"""

import copy
import json
import os
import struct
import subprocess
import tempfile
import unittest

from lfacgen import Rejected, build, cbor, rules
from lfacgen.raw import Raw, Record
from test_lfacgen import Parsed, example_input, plain_payloads, records
from test_reader import CLEAN_EXITS, ENV, TOOLS, Files, rich_input

NOW = rules.ALL
PACK_OK, PACK_REJECTED = 0, 2


def plain():
    """The worked example without its transcript: these tests write no TRSC."""
    inp = example_input()
    del inp.doc["transcript"]
    return inp


def materialize(inp, directory, raw_json=None):
    for name, data in inp.files.items():
        with open(os.path.join(directory, name), "wb") as f:
            f.write(data)
    with open(os.path.join(directory, "input.json"), "wb") as f:
        f.write(raw_json if raw_json is not None else json.dumps(inp.doc).encode("utf-8"))


def pack(*args):
    return subprocess.run([os.path.join(TOOLS, "lfacpack"), *args], capture_output=True,
                          env=ENV, timeout=120)


# ---- the inputs both writers are compared on --------------------------------

def _with_cover_and_waveform():
    inp = plain()
    inp.files["cover.jpg"] = b"\xff\xd8" + bytes(range(256)) * 9 + b"\xff\xd9"
    inp.files["peaks.bin"] = bytes([7, 250])
    inp.doc["cover"] = "cover.jpg"
    inp.doc["footer"]["waveform"] = {"interval": 30, "peaks": "peaks.bin"}
    return inp


def _rich_meta():
    inp = plain()
    inp.doc["meta"] = {
        "title": "The Long Way Round",
        "subtitle": "A Journey",
        "authors": ["A. Writer", "B. Other"],
        "narrators": ["N. Voice"],
        "publisher": "Example House",
        "language": "en-GB",
        "ids": {"isbn": "9780000000002", "asin": "B000000000", "x": ""},
        "pubdate": "2026-11-29",
        # An index written as an integer still goes out as binary64 (D1).
        "series": {"name": "Travels", "index": 2},
        "description": "Line one.\nLine two, with a tab\there and a quote \".",
        "loudness": {"i_lufs": -18.25, "lra": 7.0, "tp_dbfs": -1.0},
        "speed_hint": {"min": 0.5, "max": 3.0},
        "cover_thumb": "thumb.jpg",
        "extra": [{"key": "zz", "value_cbor": "8201f6"},
                  {"key": "a", "value_cbor": "fb3ff0000000000000"},
                  {"key": "x-private-key", "value_cbor": "a1616101"}],
    }
    return inp


def _non_ascii():
    inp = plain()
    inp.doc["meta"]["title"] = "Na\u00efve caf\u00e9 \u2014 \u65e5\u672c\u8a9e \U0001f3a7"
    inp.doc["meta"]["authors"] = ["\u00c5sa \u00d6st"]
    inp.doc["chapters"][1]["title"] = "\u7b2c\u4e8c\u7ae0"
    return inp


def _empty_meta():
    inp = plain()
    inp.doc["meta"] = {}
    inp.doc["footer"] = {}
    return inp


def _per_chapter_keys():
    inp = plain()
    inp.doc["protection"]["key_granularity"] = "chapter"
    return inp


def _many_chapters():
    inp = plain()
    inp.doc["chapters"] = [{"start_ms": 0, "depth": 0, "title": "Part One"}] + [
        {"start_ms": 100 * k, "depth": 1, "title": "Chapter %d" % k} for k in range(0, 50)]
    inp.doc["protection"]["key_granularity"] = "chapter"
    return inp


def _no_exact_length():
    inp = plain()
    del inp.doc["footer"]["total_samples"]
    inp.doc["header"]["duration_ms"] = 6000
    return inp


def _stereo_long_pause_map():
    inp = plain()
    inp.doc["header"]["channels"] = 2
    inp.doc["footer"]["pause_map"] = {
        "min_pause_ms": 150, "entries": [[200 * k, 150 + k] for k in range(1, 25)]}
    return inp


def _escapes():
    # The same title three ways in JSON: a raw character, a \u escape, and
    # a surrogate pair. Both writers must decode them to the same bytes.
    inp = plain()
    raw = json.dumps(inp.doc).replace(
        '"title": "Example"', '"title": "\\u00e9 \\ud83c\\udfa7 \\/ \\b\\f\\n\\r\\t"')
    return inp, raw.encode("utf-8")


IDENTICAL = [
    ("example-without-transcript", plain),
    ("cover-and-waveform", _with_cover_and_waveform),
    ("every-meta-key", _rich_meta),
    ("non-ascii-text", _non_ascii),
    ("empty-meta-and-footer", _empty_meta),
    ("per-chapter-key-slots", _per_chapter_keys),
    ("fifty-one-chapters", _many_chapters),
    ("no-exact-length", _no_exact_length),
    ("stereo-with-a-long-pause-map", _stereo_long_pause_map),
    ("json-escapes", _escapes),
]


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class ByteIdentity(unittest.TestCase):
    def both(self, make):
        made = make()
        inp, raw_json = made if isinstance(made, tuple) else (made, None)
        with tempfile.TemporaryDirectory() as d:
            materialize(inp, d, raw_json)
            python_file = build(d)
            out = os.path.join(d, "c.lfac")
            r = pack(d, out)
            self.assertEqual(r.returncode, PACK_OK, r.stderr.decode())
            with open(out, "rb") as f:
                return python_file, f.read(), out, d

    def test_both_writers_produce_the_same_bytes(self):
        for name, make in IDENTICAL:
            with self.subTest(name):
                python_file, c_file, _, _ = self.both(make)
                if python_file != c_file:
                    at = next(i for i, (a, b) in enumerate(zip(python_file, c_file)) if a != b) \
                        if len(python_file) == len(c_file) else min(len(python_file), len(c_file))
                    self.fail("files differ: %d vs %d bytes, first difference at %d"
                              % (len(python_file), len(c_file), at))

    def test_c_written_files_conform_and_round_trip(self):
        files = Files()
        self.addCleanup(files.dir.cleanup)
        for name, make in IDENTICAL:
            with self.subTest(name):
                _, c_file, _, _ = self.both(make)
                path = files.path(c_file)
                # No failure among the rules.
                out = json.loads(subprocess.run(
                    [os.path.join(TOOLS, "lfacconform"), "--json", path],
                    capture_output=True, env=ENV).stdout)
                self.assertEqual(out["fail"], [])
                self.assertEqual(out["not_evaluated"], [])
                self.assertEqual(out["verdict"], "conforming")
                self.assertEqual(set(out["pass"]), NOW)
                # The reader opens it, footer included, with no defects.
                info = subprocess.run([os.path.join(TOOLS, "lfacinfo"), "--json", "--footer",
                                       path], capture_output=True, env=ENV)
                self.assertEqual(info.returncode, 0)
                parsed = json.loads(info.stdout)
                self.assertEqual(parsed["defects"], [])
                self.assertEqual(parsed["footer"]["status"], "ok")

    def test_checksums_recomputed_independently(self):
        # Checksums recomputed by tests/gen match, including the
        # footer hash. Parsed and Raw share no code with the C writer.
        _, c_file, _, _ = self.both(_with_cover_and_waveform)
        p = Parsed(c_file)
        self.assertEqual(Raw(c_file).assemble(), c_file)
        self.assertEqual([r[0] for r in p.records], [1, 2, 3, 4, 5, 6, 0])

    def test_a_rejected_input_leaves_no_file(self):
        inp = plain()
        inp.doc["meta"]["description"] = "d" * 262144
        with tempfile.TemporaryDirectory() as d:
            materialize(inp, d)
            out = os.path.join(d, "c.lfac")
            r = pack(d, out)
            self.assertEqual(r.returncode, PACK_REJECTED)
            self.assertFalse(os.path.exists(out))


# ---- rejection agreement ------------------------------------------------------
#
# Each entry changes the document, and optionally a file. The class given is
# the one the Python writer reports. The C writer only has to agree on
# accept or reject, which is what the document asks of the two.

def _set(path, value):
    def m(inp):
        node = inp.doc
        for key in path[:-1]:
            node = node[key]
        node[path[-1]] = value
    return m


def _del(path):
    def m(inp):
        node = inp.doc
        for key in path[:-1]:
            node = node[key]
        del node[path[-1]]
    return m


def _file(name, data):
    def m(inp):
        inp.files[name] = data
    return m


def _many(*ms):
    def m(inp):
        for f in ms:
            f(inp)
    return m


_PROTECT = {"scheme": "full", "nonce": "00" * 8, "keys": [{"key_id": "00" * 16, "key": "00" * 16}]}

REJECTED = [
    # Class 1: the input breaks the document.
    ("unknown-top-level-key", _set(["extra_thing"], 1)),
    ("unknown-header-key", _set(["header", "chanels"], 1)),
    ("missing-header", _del(["header"])),
    ("missing-duration", _del(["header", "duration_ms"])),
    ("version-2", _set(["packaging_input_version"], 2)),
    ("version-as-float", _set(["packaging_input_version"], 1.0)),
    ("channels-3", _set(["header", "channels"], 3)),
    ("channels-as-bool", _set(["header", "channels"], True)),
    ("pre-skip-not-on-lattice", _set(["header", "pre_skip"], 312)),
    ("quantum-below-20", _set(["header", "quantum_ms"], 0)),
    ("quantum-not-a-multiple-of-20", _set(["header", "quantum_ms"], 30)),
    ("duration-as-string", _set(["header", "duration_ms"], "5995")),
    ("duration-as-float", _set(["header", "duration_ms"], 5995.0)),
    ("duration-negative", _set(["header", "duration_ms"], -1)),
    ("chapters-empty", _set(["chapters"], [])),
    ("chapters-not-an-array", _set(["chapters"], {})),
    ("chapter-missing-title", _del(["chapters", 1, "title"])),
    ("chapter-title-null", _set(["chapters", 1, "title"], None)),
    ("chapter-title-not-a-string", _set(["chapters", 1, "title"], 7)),
    ("chapter-depth-negative", _set(["chapters", 1, "depth"], -1)),
    ("meta-not-an-object", _set(["meta"], [])),
    ("meta-unknown-key", _set(["meta", "isbn"], "x")),
    ("meta-authors-not-an-array", _set(["meta", "authors"], "A")),
    ("meta-author-not-a-string", _set(["meta", "authors"], [1])),
    ("meta-ids-not-an-object", _set(["meta", "ids"], ["isbn"])),
    ("meta-ids-value-not-a-string", _set(["meta", "ids"], {"isbn": 9})),
    ("meta-series-partial", _set(["meta", "series"], {"name": "S"})),
    ("meta-series-index-not-a-number", _set(["meta", "series"], {"name": "S", "index": "1"})),
    ("meta-loudness-partial", _set(["meta", "loudness"], {"i_lufs": -18.0})),
    ("meta-loudness-unknown-key", _set(["meta", "loudness"],
                                       {"i_lufs": -18.0, "lra": 1.0, "tp_dbfs": -1.0, "x": 1})),
    ("meta-float-too-large", _set(["meta", "series"], {"name": "S", "index": 10 ** 400})),
    ("extra-defined-by-a5", _set(["meta", "extra"], [{"key": "cover_ref", "value_cbor": "01"}])),
    ("extra-key-twice", _set(["meta", "extra"], [{"key": "k", "value_cbor": "01"},
                                                 {"key": "k", "value_cbor": "02"}])),
    ("extra-uppercase-hex", _set(["meta", "extra"], [{"key": "k", "value_cbor": "F6"}])),
    ("extra-odd-hex", _set(["meta", "extra"], [{"key": "k", "value_cbor": "f"}])),
    ("extra-missing-value", _set(["meta", "extra"], [{"key": "k"}])),
    ("audio-missing-file", _set(["audio", "packets"], "nope.pkts")),
    ("audio-absolute-path", _set(["audio", "packets"], "/etc/hosts")),
    ("audio-empty-path", _set(["audio", "packets"], "")),
    ("audio-path-not-a-string", _set(["audio", "packets"], 1)),
    ("cover-missing-file", _set(["cover"], "nope.jpg")),
    ("granularity-unknown", _set(["protection", "key_granularity"], "book")),
    ("elect-not-a-boolean", _set(["protection", "elect_chunk_encryption", "trsc"], 0)),
    ("elect-trsc-without-transcript", _set(["protection", "elect_chunk_encryption", "trsc"], True)),
    ("elect-sync-without-sync", _set(["protection", "elect_chunk_encryption", "sync"], True)),
    ("elect-missing-key", _del(["protection", "elect_chunk_encryption", "sync"])),
    ("protect-no-keys", _set(["protection", "protect"], dict(_PROTECT, keys=[]))),
    ("protect-two-keys-for-title", _set(["protection", "protect"],
                                        dict(_PROTECT, keys=_PROTECT["keys"] * 2))),
    ("protect-subsample-for-full", _set(["protection", "protect"],
                                        dict(_PROTECT, subsample_enc_len=16))),
    ("protect-subsample-missing", _set(["protection", "protect"],
                                       dict(_PROTECT, scheme="subsample"))),
    ("protect-subsample-below-16", _set(["protection", "protect"],
                                        dict(_PROTECT, scheme="subsample", subsample_enc_len=8))),
    ("protect-scheme-unknown", _set(["protection", "protect"], dict(_PROTECT, scheme="cbc"))),
    ("protect-short-nonce", _set(["protection", "protect"], dict(_PROTECT, nonce="00" * 7))),
    ("protect-short-key", _set(["protection", "protect"],
                               dict(_PROTECT, keys=[{"key_id": "00" * 16, "key": "00" * 15}]))),
    ("footer-unknown-key", _set(["footer", "cover"], "x")),
    ("pause-entry-not-a-pair", _set(["footer", "pause_map", "entries"], [[1, 2, 3]])),
    ("pause-entries-not-an-array", _set(["footer", "pause_map", "entries"], 5)),
    ("waveform-missing-peaks", _set(["footer", "waveform"], {"interval": 30})),
    ("sync-not-an-array", _set(["sync"], {})),

    # Class 2: the value does not fit its field.
    ("title-over-65535-bytes", _set(["chapters", 1, "title"], "t" * 65536)),
    ("depth-256", _set(["chapters", 1, "depth"], 256)),
    ("pre-skip-over-u16", _set(["header", "pre_skip"], 960 * 70)),
    ("duration-over-u64", _set(["header", "duration_ms"], 2 ** 64)),
    ("quantum-over-u32", _set(["header", "quantum_ms"], 20 * 2 ** 31)),
    ("total-samples-over-u64", _set(["footer", "total_samples"], 2 ** 70)),
    ("pause-start-over-u32", _set(["footer", "pause_map", "entries"], [[2 ** 32, 1]])),
    ("min-pause-over-u16", _set(["footer", "pause_map", "min_pause_ms"], 65536)),
    ("waveform-interval-over-u16", _many(
        _set(["footer", "waveform"], {"interval": 65536, "peaks": "p.bin"}),
        _file("p.bin", b"\x00"))),
    ("protect-subsample-over-u16", _set(["protection", "protect"],
                                        dict(_PROTECT, scheme="subsample",
                                             subsample_enc_len=70000))),

    # Class 3: the file would fail an A.15 rule the writer evaluates.
    ("plen-zero", _file("audio.pkts", b"\x00\x00")),
    ("packets-do-not-tile", _file("audio.pkts", records(plain_payloads(300)) + b"\x05")),
    ("packets-overrun", _file("audio.pkts", records(plain_payloads(299)) + b"\x10\x00abc")),
    ("duration-too-long", _set(["header", "duration_ms"], 6001)),
    ("duration-too-short", _set(["header", "duration_ms"], 5980)),
    ("chapter-zero-not-at-zero", _set(["chapters", 0, "start_ms"], 5)),
    ("chapter-at-duration", _set(["chapters", 1, "start_ms"], 5995)),
    ("chapters-out-of-order", _set(["chapters"], [
        {"start_ms": 0, "depth": 0, "title": "a"}, {"start_ms": 900, "depth": 0, "title": "b"},
        {"start_ms": 100, "depth": 0, "title": "c"}])),
    ("chapter-depth-without-parent", _set(["chapters", 1, "depth"], 2)),
    ("chapters-same-start-same-depth", _set(["chapters", 1, "start_ms"], 0)),
    ("total-samples-above-range", _set(["footer", "total_samples"], 288001)),
    ("total-samples-below-range", _set(["footer", "total_samples"], 287040)),
    ("duration-not-the-ceiling", _set(["header", "duration_ms"], 6000)),
    ("pause-overlap", _set(["footer", "pause_map", "entries"], [[100, 400], [300, 400]])),
    ("pause-unsorted", _set(["footer", "pause_map", "entries"], [[900, 200], [100, 200]])),
    ("pause-past-the-end", _set(["footer", "pause_map", "entries"], [[5900, 200]])),
    ("pause-below-minimum", _set(["footer", "pause_map", "entries"], [[100, 149]])),
    ("waveform-interval-zero", _many(
        _set(["footer", "waveform"], {"interval": 0, "peaks": "p.bin"}), _file("p.bin", b""))),
    ("waveform-too-short", _many(
        _set(["footer", "waveform"], {"interval": 30, "peaks": "p.bin"}),
        _file("p.bin", b"\x01"))),
    ("waveform-too-long", _many(
        _set(["footer", "waveform"], {"interval": 30, "peaks": "p.bin"}),
        _file("p.bin", b"\x01\x02\x03"))),
    ("thumbnail-over-32768", _file("thumb.jpg", bytes(32769))),
    ("meta-over-262144", _set(["meta", "description"], "d" * 262144)),
    ("title-with-byte-order-mark", _set(["chapters", 1, "title"], "\ufeffTwo")),
    ("meta-title-with-byte-order-mark", _set(["meta", "title"], "\ufeffExample")),
    ("extra-with-a-tag", _set(["meta", "extra"], [{"key": "k", "value_cbor": "c100"}])),
    ("extra-with-a-nested-tag", _set(["meta", "extra"], [{"key": "k", "value_cbor": "81c100"}])),
    ("extra-truncated", _set(["meta", "extra"], [{"key": "k", "value_cbor": "82"}])),
    ("extra-two-items", _set(["meta", "extra"], [{"key": "k", "value_cbor": "0000"}])),
    ("extra-empty", _set(["meta", "extra"], [{"key": "k", "value_cbor": ""}])),
    ("extra-nested-65-deep", _set(["meta", "extra"],
                                  [{"key": "k", "value_cbor": "81" * 65 + "00"}])),
    ("extra-count-beyond-the-bytes", _set(["meta", "extra"],
                                          [{"key": "k", "value_cbor": "9a00100000"}])),
    ("core-over-2-mib", _many(
        _set(["header", "duration_ms"], 3500000), _set(["header", "quantum_ms"], 20),
        _set(["chapters"], [{"start_ms": 0, "depth": 0, "title": "One"}]),
        _set(["footer"], {}), _file("audio.pkts", b"\x01\x00\xaa" * 175000))),
]

# Raw input.json texts that must be refused before any field is looked at.
_BASE_JSON = json.dumps(plain().doc)
REJECTED_JSON = [
    ("empty-file", b""),
    ("not-json", b"hello"),
    ("top-level-array", b"[]"),
    ("byte-order-mark", b"\xef\xbb\xbf" + _BASE_JSON.encode()),
    ("invalid-utf8", _BASE_JSON.encode().replace(b"Example", b"Exam\xffple")),
    ("trailing-text", _BASE_JSON.encode() + b" x"),
    ("two-documents", _BASE_JSON.encode() * 2),
    ("duplicate-key", _BASE_JSON.replace('"channels": 1', '"channels": 1, "channels": 1').encode()),
    ("nan", _BASE_JSON.replace("-18.0", "NaN").encode()),
    ("infinity", _BASE_JSON.replace("-18.0", "-Infinity").encode()),
    ("float-overflow", _BASE_JSON.replace("-18.0", "1e999").encode()),
    ("leading-zero", _BASE_JSON.replace('"duration_ms": 5995', '"duration_ms": 05995').encode()),
    ("hex-number", _BASE_JSON.replace('"duration_ms": 5995', '"duration_ms": 0x176B').encode()),
    ("trailing-comma", _BASE_JSON.replace('"channels": 1,', '"channels": 1,,').encode()),
    ("single-quotes", _BASE_JSON.replace('"Example"', "'Example'").encode()),
    ("control-character", _BASE_JSON.replace("Example", "Exa\x01mple").encode()),
    ("bad-escape", _BASE_JSON.replace("Example", "Exa\\qmple").encode()),
    ("short-unicode-escape", _BASE_JSON.replace("Example", "Exa\\u00mple").encode()),
    ("lone-high-surrogate", _BASE_JSON.replace("Example", "Exa\\ud83cmple").encode()),
    ("lone-low-surrogate", _BASE_JSON.replace("Example", "Exa\\udfa7mple").encode()),
    ("nul-in-a-path", _BASE_JSON.replace("audio.pkts", "audio\\u0000.pkts").encode()),
    ("nested-far-too-deep", _BASE_JSON.replace('"Example"', "[" * 5000 + "]" * 5000).encode()),
]

# Inputs that look odd and must be accepted by both.
ACCEPTED = [
    ("the-example", lambda inp: None),
    # A writer trusts packet payloads: 0x18 is a 60 ms SILK frame.
    ("sixty-ms-packet", _file("audio.pkts", records(
        [b"\x18" + p[1:] if i == 10 else p for i, p in enumerate(plain_payloads(300))]))),
    ("integer-where-a-float-is-expected", _set(["meta", "loudness"],
                                               {"i_lufs": -18, "lra": 6, "tp_dbfs": -1})),
    ("null-means-absent", _many(_set(["meta", "subtitle"], None), _set(["cover"], None),
                                _set(["footer", "waveform"], None))),
    ("null-in-ids", _set(["meta", "ids"], {"isbn": "9780000000002", "asin": None})),
    ("protect-absent", _del(["protection", "protect"])),
    ("empty-strings", _many(_set(["meta", "title"], ""), _set(["chapters", 1, "title"], ""))),
    ("empty-arrays", _many(_set(["meta", "authors"], []), _set(["meta", "extra"], []),
                           _set(["sync"], []))),
    ("title-of-exactly-65535-bytes", _set(["chapters", 1, "title"], "t" * 65535)),
    ("meta-of-exactly-the-cap", None),          # filled in below
    ("extra-indefinite-length", _set(["meta", "extra"], [{"key": "k", "value_cbor": "9f0102ff"}])),
    ("extra-nested-64-deep", _set(["meta", "extra"],
                                  [{"key": "k", "value_cbor": "81" * 64 + "00"}])),
    ("parent-shares-start-with-child", _set(["chapters"], [
        {"start_ms": 0, "depth": 0, "title": "Part"}, {"start_ms": 0, "depth": 1, "title": "One"},
        {"start_ms": 3020, "depth": 1, "title": "Two"}])),
    ("path-with-dot-dot", _set(["audio", "packets"], "./x/../audio.pkts")),
    ("a-valid-protect-object", _set(["protection", "protect"], _PROTECT)),
    ("pause-map-empty", _set(["footer", "pause_map"], {"min_pause_ms": 150, "entries": []})),
    ("minus-zero-duration-field", _set(["header", "pre_skip"], 0)),
]


def _meta_at_cap(inp):
    # Find the description length that makes the encoded META exactly
    # 262 144 bytes: the cap is inclusive.
    inp.doc["meta"]["description"] = ""
    with tempfile.TemporaryDirectory() as d:
        materialize(inp, d)
        base = len(Parsed(build(d)).body(b"META"))
    # The description's own head grows from 1 byte to 5 at this length.
    inp.doc["meta"]["description"] = "d" * (262144 - base - 4)


ACCEPTED = [(n, _meta_at_cap if n == "meta-of-exactly-the-cap" else m) for n, m in ACCEPTED]


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class RejectionAgreement(unittest.TestCase):
    def decide(self, inp, raw_json=None):
        """Returns (python_accepts, c_accepts)."""
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(os.path.join(d, "x"))               # for the dot-dot path case
            materialize(inp, d, raw_json)
            try:
                build(d)
                py = True
            except Rejected:
                py = False
            r = pack("--check-only", d)
            self.assertIn(r.returncode, (PACK_OK, PACK_REJECTED),
                          "lfacpack status %d: %s" % (r.returncode, r.stderr.decode()))
            return py, r.returncode == PACK_OK

    def test_both_reject_every_bad_input(self):
        seen = set()
        for name, mutate in REJECTED:
            with self.subTest(name):
                inp = plain()
                mutate(inp)
                self.assertEqual(self.decide(inp), (False, False))
                seen.add(name)
        self.assertEqual(len(seen), len(REJECTED))

    def test_both_reject_every_bad_json_text(self):
        for name, raw in REJECTED_JSON:
            with self.subTest(name):
                self.assertEqual(self.decide(plain(), raw), (False, False))

    def test_both_accept_the_odd_but_valid(self):
        for name, mutate in ACCEPTED:
            with self.subTest(name):
                inp = plain()
                mutate(inp)
                self.assertEqual(self.decide(inp), (True, True))

    def test_each_rejection_class_is_represented(self):
        # At least one bad input for each of the three classes.
        classes = set()
        for name, mutate in REJECTED:
            inp = plain()
            mutate(inp)
            with tempfile.TemporaryDirectory() as d:
                materialize(inp, d)
                try:
                    build(d)
                except Rejected as e:
                    classes.add(e.cls)
        self.assertEqual(classes, {1, 2, 3})


# ---- invalid files for the metadata rules ---------------------------------------------

def _meta(body):
    def m(r):
        r.section(b"META").body = body
    return m


def _meta_edit(old, new):
    def m(r):
        s = r.section(b"META")
        assert old in s.body
        s.body = s.body.replace(old, new, 1)
    return m


def _prot(patch):
    def m(r):
        s = r.section(b"PROT")
        b = bytearray(s.body)
        patch(b, r)
        s.body = bytes(b)
    return m


def _scheme3(b, r):
    b[0] = 3


def _subsample8(b, r):
    b[0] = 2
    struct.pack_into("<H", b, 2, 8)
    r.header["flags"] |= 1


def _granularity2(b, r):
    b[1] = 2


def _two_keys(b, r):
    struct.pack_into("<H", b, 4, 2)
    b.extend(bytes(16))


def _per_chapter_one_key(b, r):
    b[1] = 1          # the file has two chapters and one key slot


def _flag_without_scheme(b, r):
    r.header["flags"] |= 1


def _scheme_without_flag(b, r):
    b[0] = 1


def _key_id_when_unprotected(b, r):
    b[10] = 0x55


def _nonce_when_unprotected(b, r):
    r.header["enc_nonce"] = b"\x01" + bytes(7)


def _prot_reserved(b, r):
    b[6] = 1


def _prot_short(b, r):
    del b[4:]


_T = cbor.tstr
_SORTED_SWAP = cbor.map_([(_T("title"), _T("Example"))])     # a valid one-key map
_SWAPPED = b"\xa2" + _T("authors") + cbor.array([_T("A")]) + _T("title") + _T("T")
_HALF_FLOAT = b"\xa1" + _T("series") + b"\xa2" + _T("name") + _T("S") + _T("index") + b"\xf9\x3c\x00"
_INDEFINITE = b"\xa1" + _T("title") + b"\x7f" + _T("Exa") + _T("mple") + b"\xff"
_LONG_HEAD = b"\xa1" + _T("title") + b"\x78\x07Example"       # a 2-byte head for a 7-byte string
_DUP_KEY = b"\xa2" + _T("title") + _T("A") + _T("title") + _T("B")
_TAGGED = b"\xa1" + _T("pubdate") + b"\xc0" + _T("2026-11-29")
_TITLE_INT = b"\xa1" + _T("title") + b"\x07"
_AUTHORS_TEXT = b"\xa1" + _T("authors") + _T("not an array")
_INDEX_INT = b"\xa1" + _T("series") + b"\xa2" + _T("name") + _T("S") + _T("index") + b"\x02"
_HASH_SHORT = b"\xa1" + _T("cover_ref") + b"\xa2" + _T("len") + b"\x05" + _T("hash") + b"\x44abcd"
_BAD_UTF8 = b"\xa1" + _T("title") + b"\x63\xff\xfe\xfd"
_BOM = b"\xa1" + _T("title") + _T("\ufeffExample")
_BAD_UTF8_NESTED = b"\xa1" + _T("ids") + b"\xa1" + _T("isbn") + b"\x62\xc3\x28"
_NOT_A_MAP = cbor.array([_T("title")])
_INT_KEY = b"\xa1\x01" + _T("x")
_TRAILING = _SORTED_SWAP + b"\x00"
_BIG_THUMB = b"\xa1" + _T("cover_thumb") + cbor.bstr(bytes(32769))
_BIG_BODY = b"\xa1" + _T("description") + _T("d" * 262144)


def _cover_hash(r):
    s = r.section(b"META")
    at = s.body.index(b"\x64hash\x48") + 6
    s.body = s.body[:at] + bytes([s.body[at] ^ 1]) + s.body[at + 1:]


def _cover_len(r):
    s = r.section(b"META")
    at = s.body.index(b"\x63len\x19") + 5
    # 512 where the art is 504 bytes. Still a shortest-form head, so the
    # length is the only thing wrong.
    s.body = s.body[:at] + b"\x02\x00" + s.body[at + 2:]


def _cover_ref_without_art(r):
    r.records.remove(r.record(0x04))


def _art_without_cover_ref(r):
    r.records.append(Record(0x04, b"\xff\xd8\xff\xd9"))
    r.records.sort(key=lambda rec: rec.rtag)


def _edition_id_bad(r):
    s = r.section(b"SYNC")
    at = s.body.index(b"isbn-0")
    s.body = s.body[:at] + b"\xff" + s.body[at + 1:]


INVALID_META = [
    ("meta-cut-mid-item", "plain", lambda r: _meta(Raw(r.assemble()).section(b"META").body[:-3])(r),
     ["META-WELLFORMED"]),
    ("meta-not-a-map", "plain", _meta(_NOT_A_MAP), ["META-WELLFORMED"]),
    ("meta-integer-key", "plain", _meta(_INT_KEY), ["META-WELLFORMED"]),
    ("meta-trailing-byte", "plain", _meta(_TRAILING), ["META-WELLFORMED"]),
    ("meta-keys-out-of-order", "plain", _meta(_SWAPPED), ["META-CBOR-DETERMINISTIC"]),
    ("meta-half-float", "plain", _meta(_HALF_FLOAT), ["META-CBOR-DETERMINISTIC"]),
    ("meta-indefinite-string", "plain", _meta(_INDEFINITE), ["META-CBOR-DETERMINISTIC"]),
    ("meta-long-head", "plain", _meta(_LONG_HEAD), ["META-CBOR-DETERMINISTIC"]),
    ("meta-duplicate-key", "plain", _meta(_DUP_KEY), ["META-CBOR-DETERMINISTIC"]),
    ("meta-oversized-body", "plain", _meta(_BIG_BODY), ["META-BODY-CAP"]),
    ("meta-oversized-thumbnail", "plain", _meta(_BIG_THUMB), ["META-BODY-CAP"]),
    ("meta-tag", "plain", _meta(_TAGGED), ["META-KEYS-VALID"]),
    ("meta-title-as-integer", "plain", _meta(_TITLE_INT), ["META-KEYS-VALID"]),
    ("meta-authors-as-text", "plain", _meta(_AUTHORS_TEXT), ["META-KEYS-VALID"]),
    ("meta-index-as-integer", "plain", _meta(_INDEX_INT), ["META-KEYS-VALID"]),
    # cover_ref with a 4-byte hash is the wrong type, and with no record
    # 0x04 in the file it is also a cover_ref with nothing to describe.
    ("meta-cover-hash-short", "plain", _meta(_HASH_SHORT), ["META-KEYS-VALID", "META-COVER-REF"]),
    ("cover-ref-hash", "rich", _cover_hash, ["META-COVER-REF"]),
    ("cover-ref-len", "rich", _cover_len, ["META-COVER-REF"]),
    ("cover-ref-without-art", "rich", _cover_ref_without_art, ["META-COVER-REF"]),
    ("art-without-cover-ref", "plain", _art_without_cover_ref, ["META-COVER-REF"]),
    ("prot-scheme-3", "plain", _prot(_scheme3), ["PROT-FIELDS-VALID"]),
    ("prot-subsample-8", "plain", _prot(_subsample8), ["PROT-FIELDS-VALID"]),
    ("prot-granularity-2", "plain", _prot(_granularity2), ["PROT-FIELDS-VALID"]),
    ("prot-too-short", "plain", _prot(_prot_short), ["PROT-FIELDS-VALID"]),
    ("prot-two-keys-per-title", "plain", _prot(_two_keys), ["PROT-KEYCOUNT"]),
    ("prot-one-key-per-chapter", "plain", _prot(_per_chapter_one_key), ["PROT-KEYCOUNT"]),
    ("prot-flag-without-scheme", "plain", _prot(_flag_without_scheme), ["PROT-SCHEME-FLAG"]),
    ("prot-scheme-without-flag", "plain", _prot(_scheme_without_flag), ["PROT-SCHEME-FLAG"]),
    ("prot-key-id-when-unprotected", "plain", _prot(_key_id_when_unprotected),
     ["PROT-SCHEME-FLAG"]),
    ("prot-nonce-when-unprotected", "plain", _prot(_nonce_when_unprotected),
     ["PROT-SCHEME-FLAG"]),
    ("prot-reserved-bytes", "plain", _prot(_prot_reserved), ["RESERVED-ZERO"]),
    ("meta-invalid-utf8", "plain", _meta(_BAD_UTF8), ["TEXT-UTF8"]),
    ("meta-byte-order-mark", "plain", _meta(_BOM), ["TEXT-UTF8"]),
    ("meta-invalid-utf8-nested", "plain", _meta(_BAD_UTF8_NESTED), ["TEXT-UTF8"]),
    ("edition-id-invalid-utf8", "rich", _edition_id_bad, ["TEXT-UTF8"]),
]


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class M2Rules(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.bases = {"plain": plain().build(), "rich": rich_input().build()}

    def conform(self, data):
        p = subprocess.run([os.path.join(TOOLS, "lfacconform"), "--json",
                            self.files.path(data)], capture_output=True, env=ENV)
        self.assertIn(p.returncode, CLEAN_EXITS, p.stderr.decode())
        return json.loads(p.stdout)

    def test_invalid_files(self):
        covered = set()
        for name, base, mutate, must_fail in INVALID_META:
            with self.subTest(name):
                r = Raw(self.bases[base])
                mutate(r)
                data = r.assemble()
                out = self.conform(data)
                failed = {f["rule"] for f in out["fail"]}
                unevaluated = {n["rule"] for n in out["not_evaluated"]}
                self.assertEqual(failed, set(must_fail), out["fail"])
                # Two of these files set header flag bit 0. A checker with
                # no keys then cannot read the payloads, and says so.
                claims_encrypted = bool(struct.unpack_from("<H", data, 6)[0] & 1)
                self.assertEqual(unevaluated,
                                 rules.not_evaluated(must_fail, NOW, has_sync=base == "rich",
                                                     encrypted_without_keys=claims_encrypted),
                                 out["not_evaluated"])
                covered.update(must_fail)
        # One invalid file for every metadata and layout rule.
        self.assertTrue(set(rules.GROUPS["metadata"]) <= covered)

    def test_unevaluable_parts_are_named(self):
        # A by-part rule that passes says which parts it could not check.
        r = Raw(self.bases["plain"])
        _meta(_NOT_A_MAP)(r)
        p = subprocess.run([os.path.join(TOOLS, "lfacconform"), self.files.path(r.assemble())],
                           capture_output=True, env=ENV)
        line = next(l for l in p.stdout.decode().splitlines() if l.startswith("META-BODY-CAP"))
        self.assertIn("pass", line)
        self.assertIn("cover_thumb", line)

    def test_a_wellformed_map_with_wrong_types_still_has_its_text_checked(self):
        # TEXT-UTF8's META part needs META-WELLFORMED only (A.15), so a
        # failure of META-KEYS-VALID must not hide it.
        body = (b"\xa2" + _T("title") + b"\x07" + _T("subtitle") + b"\x62\xc3\x28")
        r = Raw(self.bases["plain"])
        _meta(body)(r)
        out = self.conform(r.assemble())
        self.assertEqual({f["rule"] for f in out["fail"]}, {"META-KEYS-VALID", "TEXT-UTF8"})


if __name__ == "__main__":
    unittest.main()
