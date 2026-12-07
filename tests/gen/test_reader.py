# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The C tools against generator-built files.

The fixtures are built here, from the Python writer and the lower-level
layout in lfacgen/raw.py, and never committed, so they cannot go stale. The tools under test are the C binaries, found through
LFAC_TOOLS_DIR. ctest sets it. Without it these tests are skipped.

For every invalid file the test states the rules that must fail. The rules
that must come back "not evaluated" are computed from a copy of A.15's
Needs column (lfacgen/rules.py).
"""

import json
import os
import random
import struct
import subprocess
import tempfile
import unittest

from lfacgen import chunks, rules
from lfacgen.raw import Raw, Record, Section
from test_lfacgen import Input, Parsed, example_input, records

TOOLS = os.environ.get("LFAC_TOOLS_DIR")
ALL_RULES = rules.ALL   # every rule lfacconform implements

# lfacinfo: 0 opened, 2 rejected. lfacconform: 0 conforming, 1
# non-conforming, 4 incomplete. Anything else is a crash or a sanitizer
# report, which ASAN_OPTIONS below turns into exit status 99.
CLEAN_EXITS = {0, 1, 2, 4}
ENV = dict(os.environ, ASAN_OPTIONS="exitcode=99:abort_on_error=0",
           UBSAN_OPTIONS="halt_on_error=1:exitcode=99")


def run(tool, path, *flags):
    return subprocess.run([os.path.join(TOOLS, tool), *flags, path], capture_output=True,
                          env=ENV, timeout=120)


class Files:
    """Writes fixture bytes to a scratch directory for the tools to read."""

    def __init__(self):
        self.dir = tempfile.TemporaryDirectory()
        self.count = 0

    def path(self, data):
        self.count += 1
        p = os.path.join(self.dir.name, "f%04d.lfac" % self.count)
        with open(p, "wb") as f:
            f.write(data)
        return p


def no_transcript_input():
    inp = example_input()
    del inp.doc["transcript"]
    return inp


def rich_input():
    """Two sync editions, a waveform and cover art, on top of the example."""
    inp = example_input()
    edition = lambda i: {"edition_id": "isbn-%d" % i, "locator_scheme": 1,
                         "anchor_granularity": 1, "content_hash": "%02x" % (i + 1) * 32,
                         "chunks": [{"path": "s%d.zst" % i, "raw_len": 12}, None]}
    inp.doc["sync"] = [edition(0), edition(1)]
    inp.doc["cover"] = "cover.jpg"
    inp.doc["footer"]["waveform"] = {"interval": 30, "peaks": "peaks.bin"}
    # Each is a 12-byte anchor stream: two anchors with short locators.
    anchors = lambda a, b: chunks.compress(chunks.anchor_stream([(0, 0, a), (100, 0, b)]))
    inp.files.update({"s0.zst": anchors(b"/4/2", b"/6"),
                      "s1.zst": anchors(b"/2/8", b"/9"),
                      "cover.jpg": b"\xff\xd8" + bytes(500) + b"\xff\xd9",
                      "peaks.bin": bytes([40, 90])})
    return inp


# ---- invalid files -----------------------------------------------------------
#
# Each entry: name, the base file, a function that changes the parsed file,
# keyword arguments for Raw.assemble, and the rules that must fail.

def _hdr(**fields):
    def m(r):
        r.header.update(fields)
    return m


def _flags(bit):
    def m(r):
        r.header["flags"] |= 1 << bit
    return m


def _swap(a, b):
    def m(r):
        i, j = r.sections.index(r.section(a)), r.sections.index(r.section(b))
        r.sections[i], r.sections[j] = r.sections[j], r.sections[i]
    return m


def _two_meta(r):
    meta = r.section(b"META")
    r.sections.insert(1, Section(meta.tag, meta.sflags, meta.body))


def _nonzero_padding(r):
    s = next(s for s in r.sections if len(s.body) % 8)
    s.pad = b"\x01" + bytes(-len(s.body) % 8 - 1)


def _sflags(tag, bit):
    def m(r):
        r.section(tag).sflags |= 1 << bit
    return m


def _plen_zero(r):
    audi = r.section(b"AUDI")
    audi.body = b"\x00\x00" + audi.body[2:]


def _audi_residue(r):
    r.section(b"AUDI").body += b"\x07"


def _sync_residue(r):
    r.section(b"SYNC").body += bytes(3)


def _sync_granularity(r):
    s = r.section(b"SYNC")
    s.body = s.body[:9] + b"\x03" + s.body[10:]      # first descriptor's anchor_granularity


def _sync_chapter_count(r):
    s = r.section(b"SYNC")
    id_len = struct.unpack_from("<H", s.body, 10)[0]
    at = 8 + 36 + id_len
    # One chapter fewer, with the directory shortened to match, so the walk
    # still tiles and only the comparison with CHAP fails.
    s.body = s.body[:at] + struct.pack("<I", 1) + s.body[at + 4:at + 20] + s.body[at + 36:]


def _sync_128_editions(r):
    one = struct.pack("<BBH", 1, 1, 1) + bytes(32) + b"e" + struct.pack("<I", 2) + bytes(32)
    r.section(b"SYNC").body = struct.pack("<H6x", 128) + one * 128
    # These editions have no chunks, so CDAT keeps only the transcript's,
    # which comes first (A.12).
    comp_len = struct.unpack_from("<I", r.section(b"TRSC").body, 8 + 8)[0]
    r.section(b"CDAT").body = r.section(b"CDAT").body[:comp_len]


def _foot_no_tile(r):
    last = r.records[-1]
    last.rlen = len(last.body) + 4


def _foot_repeat(r):
    five = r.record(0x05)
    r.records.append(Record(0x05, five.body))


def _end_offset(r):
    r.end_offset_delta = 8


def _end_hash(r):
    r.end_hash_xor = 1


def _table_missing(r):
    t = r.record(0x01)
    count = struct.unpack_from("<H", t.body)[0]
    t.auto = False
    t.body = struct.pack("<H", count - 1) + t.body[2:-20]


def _stale_file_hash(r):
    s = r.record(0x02)
    s.auto = False
    s.body = struct.pack("<Q", struct.unpack_from("<Q", s.body)[0] ^ 1) + s.body[8:]


def _stale_audi_hash(r):
    s = r.record(0x02)
    s.auto = False
    i = [x.tag for x in r.sections].index(b"AUDI")
    at = 10 + 12 * i + 4
    s.body = s.body[:at] + bytes([s.body[at] ^ 1]) + s.body[at + 1:]


def _total_samples(value):
    def m(r):
        r.record(0x05).body = struct.pack("<Q", value)
    return m


def _pause_overlap(r):
    r.record(0x06).body = struct.pack("<HHIIIII", 150, 0, 2, 100, 400, 300, 400)


def _pause_count(r):
    p = r.record(0x06)
    p.body = p.body[:4] + struct.pack("<I", 2) + p.body[8:]


def _waveform_short(r):
    w = r.record(0x03)
    w.body = struct.pack("<HI", 30, 1) + w.body[6:7]


def _five_before_two(r):
    five = r.record(0x05)
    r.records.remove(five)
    r.records.insert(1, five)


def _reserved_record_byte(r):
    r.record(0x05).reserved = 1


def _body_len_past_eof(r):
    r.section(b"AUDI").body_len = 10 ** 9


# The stale-hash fixtures must be computed after the rest of the file is
# final, so they are applied to an already assembled file.
SECOND_PASS = {_stale_file_hash, _stale_audi_hash, _table_missing}

INVALID = [
    ("wrong-magic", "example", _hdr(magic=b"LFAX"), {}, ["HDR-MAGIC-VERSION"]),
    ("version-major-2", "example", _hdr(major=2), {}, ["HDR-MAGIC-VERSION"]),
    ("bad-crc", "example", _hdr(), {"fix_crc": "break"}, ["HDR-CRC-VARIANT"]),
    ("codec-id-2", "example", _hdr(codec_id=2), {}, ["HDR-CODEC-CHANNELS"]),
    ("channels-3", "example", _hdr(channels=3), {}, ["HDR-CODEC-CHANNELS"]),
    ("payload-off-16-late", "example", _hdr(), {"payload_delta": 16}, ["HDR-OFFSETS"]),
    ("flag-bit-2", "example", _flags(2), {}, ["HDR-FLAG-RESERVED"]),
    ("flag-trsc-without-trsc", "plain", _flags(1), {}, ["HDR-FLAGS-SECTIONS"]),
    ("pre-skip-312", "example", _hdr(pre_skip=312), {}, ["HDR-PRESKIP-LATTICE"]),
    # total_samples is present, so its duration rule fails with it. And
    # 6015 ms at a 2000 ms quantum wants four seek entries, not three.
    ("duration-one-packet-long", "example", _hdr(duration_ms=6015), {},
     ["HDR-DURATION-RECORDS", "FOOT-SAMPLES-DURATION", "SEEK-BODY-CONSISTENT"]),
    ("core-over-2-mib", "big-core", _hdr(), {}, ["HDR-CORE-BOUND"]),
    ("seek-before-chap", "plain", _swap(b"CHAP", b"SEEK"), {}, ["SECT-ORDER"]),
    ("two-meta", "plain", _two_meta, {}, ["SECT-ORDER"]),
    ("non-zero-padding", "example", _nonzero_padding, {}, ["SECT-ALIGN"]),
    ("sflags-bit0-on-meta", "example", _sflags(b"META", 0), {}, ["SECT-SFLAGS-COMPRESS"]),
    ("sflags-bit1-on-chap", "example", _sflags(b"CHAP", 1), {}, ["PROT-SFLAGS-SECTION"]),
    ("reserved-header-flag", "example", _flags(5), {}, ["RESERVED-ZERO"]),
    ("reserved-sflags-bit", "example", _sflags(b"SEEK", 9), {}, ["RESERVED-ZERO"]),
    ("reserved-record-byte", "example", _reserved_record_byte, {}, ["RESERVED-ZERO"]),
    # A plen of 0 also stops the tiling walk.
    ("plen-zero", "example", _plen_zero, {}, ["AUDI-PLEN-NONZERO", "AUDI-RECORDS-TILE"]),
    ("audi-does-not-tile", "example", _audi_residue, {}, ["AUDI-RECORDS-TILE"]),
    ("sync-residue", "rich", _sync_residue, {}, ["SYNC-DESCRIPTOR-WALK"]),
    ("sync-anchor-granularity-3", "rich", _sync_granularity, {}, ["SYNC-DESCRIPTOR-WALK"]),
    ("sync-chapter-count", "rich", _sync_chapter_count, {}, ["SYNC-DESCRIPTOR-WALK"]),
    ("sync-128-editions", "rich", _sync_128_editions, {}, ["SYNC-EDITION-COUNT"]),
    ("footer-does-not-tile", "example", _foot_no_tile, {}, ["FOOT-RECORDS-TILE"]),
    ("footer-repeated-rtag", "example", _foot_repeat, {}, ["FOOT-RECORDS-TILE"]),
    ("end-record-offset", "example", _end_offset, {}, ["FOOT-END-RECORD"]),
    ("footer-hash-mismatch", "example", _end_hash, {}, ["FOOT-HASH"]),
    ("table-missing-a-section", "example", _table_missing, {}, ["FOOT-TABLE-SCOPE"]),
    ("stale-whole-file-hash", "example", _stale_file_hash, {}, ["FOOT-FILE-HASH"]),
    ("stale-audi-hash", "example", _stale_audi_hash, {}, ["FOOT-SECTION-HASH"]),
    # 300 records hold at most 288 000 samples. One more also breaks the
    # ceiling rule against duration_ms.
    ("total-samples-beyond-n", "example", _total_samples(288001), {},
     ["FOOT-SAMPLES-RANGE", "FOOT-SAMPLES-DURATION"]),
    ("duration-not-the-ceiling", "example", _total_samples(287700), {},
     ["FOOT-SAMPLES-DURATION"]),
    ("overlapping-pauses", "example", _pause_overlap, {}, ["FOOT-PAUSEMAP-ORDER"]),
    ("waveform-count-short", "rich", _waveform_short, {}, ["FOOT-WAVEFORM-COUNT"]),
    ("record-06-rlen-vs-count", "example", _pause_count, {}, ["FOOT-RECORD-LENGTHS"]),
    ("record-05-before-02", "example", _five_before_two, {}, ["FOOT-RECORD-ORDER"]),
    ("body-len-past-eof", "example", _body_len_past_eof, {}, ["SECT-FRAMING-BOUNDS"]),
]


class Bases:
    """The valid files the fixtures start from, built once."""

    def __init__(self):
        big = no_transcript_input()
        big.doc["header"].update(duration_ms=3500000, quantum_ms=20)
        big.doc["chapters"] = big.doc["chapters"][:1]
        big.doc["footer"] = {}
        big.files["audio.pkts"] = b"\x01\x00\x08" * 175000
        self.data = {
            "example": example_input().build(),
            "plain": no_transcript_input().build(),
            "rich": rich_input().build(),
            # Over 2 MiB of SEEK ahead of AUDI. A writer refuses this, so
            # it is built with that one check turned off.
            "big-core": big.build(enforce_core_bound=False),
        }


def build_invalid(base, mutate, options):
    r = Raw(base)
    if mutate in SECOND_PASS:
        # These take over a derived record, so the record has to be right
        # first: assemble once, then change it.
        r = Raw(r.assemble())
        for rec in r.records:
            rec.auto = False
        mutate(r)
        return r.assemble()
    mutate(r)
    if not options:
        return r.assemble()
    # The two header-only fixtures. The whole-file hash covers the header,
    # so the field is changed first and the file laid out around it: the
    # header is then the only thing wrong.
    r = Raw(r.assemble())
    if options.get("fix_crc") == "break":
        r.header["crc32"] ^= 0xFF
        return r.assemble(fix_crc=False)
    r.header["payload_off"] += options["payload_delta"]
    return r.assemble(fix_offsets=False)


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class Conformance(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.bases = Bases()

    def conform(self, data, *flags):
        p = run("lfacconform", self.files.path(data), "--json", *flags)
        self.assertIn(p.returncode, CLEAN_EXITS, p.stderr.decode())
        return json.loads(p.stdout)

    def test_valid_files_are_conforming(self):
        for name in ("example", "plain", "rich"):
            with self.subTest(name):
                out = self.conform(self.bases.data[name])
                self.assertEqual(out["verdict"], "conforming")
                self.assertEqual(out["fail"], [])
                self.assertEqual(out["not_evaluated"], [])
                self.assertEqual(set(out["pass"]), ALL_RULES)
                self.assertEqual(out["rules_implemented"], len(ALL_RULES))
                self.assertEqual(len(out["not_implemented"]), 56 - len(ALL_RULES))

    def test_rule_names_match_a15(self):
        out = self.conform(self.bases.data["example"])
        named = set(out["pass"]) | set(out["not_implemented"])
        self.assertEqual(named, set(rules.NEEDS))

    def test_invalid_files(self):
        covered = set()
        for name, base, mutate, options, must_fail in INVALID:
            with self.subTest(name):
                data = build_invalid(self.bases.data[base], mutate, options)
                out = self.conform(data)
                failed = {f["rule"] for f in out["fail"]}
                unevaluated = {n["rule"] for n in out["not_evaluated"]}
                self.assertEqual(failed, set(must_fail), out["fail"])
                # Derived from A.15's Needs column, not written by hand.
                self.assertEqual(unevaluated,
                                 rules.not_evaluated(must_fail, ALL_RULES, has_sync=base == "rich"),
                                 out["not_evaluated"])
                self.assertEqual(out["verdict"], "non-conforming")
                for n in out["not_evaluated"]:
                    self.assertTrue(n["blocked_by"])     # every one names its blocker
                covered.update(must_fail)
        # One invalid file for every container rule. The other groups
        # are covered in their own test files.
        self.assertTrue(frozenset(rules.GROUPS["container"]) <= covered)

    def test_truncated_file(self):
        data = self.bases.data["example"]
        cut = Parsed(data).section(b"AUDI")[3] + 100      # mid-section
        out = self.conform(data[:cut])
        self.assertEqual({f["rule"] for f in out["fail"]}, {"SECT-FRAMING-BOUNDS"})
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated(["SECT-FRAMING-BOUNDS"], ALL_RULES))

    def test_wrong_magic_blocks_everything_else(self):
        data = build_invalid(self.bases.data["example"], _hdr(magic=b"LFAX"), {})
        out = self.conform(data)
        self.assertEqual(len(out["not_evaluated"]), len(ALL_RULES) - 1)
        self.assertEqual(out["pass"], [])

    def test_bad_crc_blocks_nothing(self):
        # A.15: a wrong CRC variant is the likeliest mistake of a new
        # writer, and its author needs the other results.
        data = build_invalid(self.bases.data["example"], _hdr(), {"fix_crc": "break"})
        out = self.conform(data)
        self.assertEqual(out["not_evaluated"], [])
        self.assertEqual(len(out["pass"]), len(ALL_RULES) - 1)

    def test_void_footer_blocks_the_footer_rules(self):
        data = build_invalid(self.bases.data["example"], _end_hash, {})
        blocked = {n["rule"] for n in self.conform(data)["not_evaluated"]}
        footer_rules = {r for r, needs in rules.NEEDS.items() if "FOOTER" in needs}
        self.assertEqual(blocked, footer_rules & ALL_RULES)
        self.assertGreaterEqual(len(blocked), 9)

    def test_absent_optional_structures_pass(self):
        # A.15: nothing to check is a pass. No SYNC, no waveform.
        out = self.conform(self.bases.data["plain"])
        for rule in ("SYNC-DESCRIPTOR-WALK", "SYNC-EDITION-COUNT", "FOOT-WAVEFORM-COUNT"):
            self.assertIn(rule, out["pass"])


def unknown_tags_file(base):
    """A reader-only fixture: one unrecognized section
    before AUDI and one unrecognized footer record."""
    r = Raw(base)
    at = r.sections.index(r.section(b"AUDI"))
    r.sections.insert(at, Section(b"XTRA", 0, b"not for a 1.0 reader"))
    r.records.append(Record(0x80, b"private use"))
    return r.assemble()


def any_order_file(base):
    """Footer records out of the order A.13 requires of a writer."""
    r = Raw(base)
    r.records.reverse()
    return r.assemble()


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class ReaderFixtures(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.base = example_input().build()

    def conform(self, data, *flags):
        return json.loads(run("lfacconform", self.files.path(data), "--json", *flags).stdout)

    def info(self, data, *flags):
        p = run("lfacinfo", self.files.path(data), "--json", *flags)
        return p.returncode, json.loads(p.stdout)

    def test_unknown_tags(self):
        data = unknown_tags_file(self.base)
        # A reader skips both by length and still reads the file.
        code, out = self.info(data, "--footer")
        self.assertEqual(code, 0)
        tags = [s["tag"] for s in out["sections"]]
        self.assertEqual(tags, ["META", "PROT", "CHAP", "TRSC", "SEEK", "XTRA", "AUDI",
                                "CDAT", "FOOT"])
        self.assertFalse(out["sections"][5]["known"])
        self.assertEqual(out["footer"]["status"], "ok")
        self.assertIn(0x80, [r["rtag"] for r in out["footer"]["records"]])
        # FOOT records 0x01 and 0x02 list the unknown section like any
        # other, so the table still matches the walk.
        self.assertEqual(out["defects"], [])
        # The default role flags it: a 1.0 writer must not emit one.
        self.assertEqual({f["rule"] for f in self.conform(data)["fail"]}, {"SECT-ORDER"})
        self.assertEqual(self.conform(data, "--as-reader")["verdict"], "conforming")

    def test_any_order(self):
        data = any_order_file(self.base)
        code, out = self.info(data, "--footer")
        self.assertEqual((code, out["footer"]["status"]), (0, "ok"))
        self.assertEqual(out["footer"]["total_samples"], 287731)
        self.assertEqual({f["rule"] for f in self.conform(data)["fail"]},
                         {"FOOT-RECORD-ORDER"})
        self.assertEqual(self.conform(data, "--as-reader")["verdict"], "conforming")


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class Reader(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.bases = Bases()
        cls.data = cls.bases.data["example"]
        cls.p = Parsed(cls.data)

    def info(self, data, *flags):
        p = run("lfacinfo", self.files.path(data), "--json", *flags)
        self.assertIn(p.returncode, CLEAN_EXITS, p.stderr.decode())
        return p.returncode, json.loads(p.stdout), p.stderr.decode()

    def test_header_and_sections_match_the_writer(self):
        code, out, _ = self.info(self.data)
        self.assertEqual(code, 0)
        h, p = out["header"], self.p
        self.assertEqual((h["version_major"], h["version_minor"], h["flags"], h["codec_id"],
                          h["channels"], h["pre_skip"], h["duration_ms"]),
                         (1, 0, 2, 1, 1, 960, 5995))
        self.assertEqual((h["seek_index_off"], h["payload_off"], h["footer_off"],
                          h["first_section_off"], h["crc32"]),
                         (p.seek_off, p.payload_off, p.footer_off, 64, p.crc))
        got = [(s["tag"].encode(), s["offset"], s["sflags"], s["body_off"], s["body_len"],
                s["framed_len"]) for s in out["sections"][:-1]]
        self.assertEqual(got, p.sections)
        foot = out["sections"][-1]
        self.assertEqual((foot["tag"], foot["offset"], foot["body_len"]),
                         ("FOOT", p.foot[0], p.foot[2]))

    def test_footer_forward_and_from_the_end(self):
        code, out, _ = self.info(self.data, "--footer")
        self.assertEqual(out["footer"]["status"], "ok")
        self.assertEqual([(r["rtag"], r["body_off"], r["rlen"]) for r in out["footer"]["records"]],
                         [(r[0], r[2], r[3]) for r in self.p.records])
        self.assertEqual(out["footer"]["total_samples"], 287731)
        # From the trailer at EOF-24, with the head of the file destroyed.
        wrecked = bytes(64) + self.data[64:]
        code, out, _ = self.info(wrecked, "--from-end")
        self.assertEqual((code, out["footer_off"]), (0, self.p.footer_off))
        self.assertEqual(self.info(wrecked)[0], 2)

    def ranges(self, stderr):
        return [(int(a), int(b)) for _, a, b in (line.split() for line in stderr.splitlines()
                                                 if line.startswith("read "))]

    def test_open_never_reads_audi_or_cdat_bodies(self):
        # Opening touches the header and the navigation core. It
        # reads the 16-byte framing of AUDI and CDAT during the walk and
        # never their bodies.
        audi, cdat = self.p.section(b"AUDI"), self.p.section(b"CDAT")
        for flags in ((), ("--footer",)):
            _, _, err = self.info(self.data, "--trace-reads", *flags)
            got = self.ranges(err)
            self.assertEqual(got[0], (0, 64))
            for off, length in got:
                for s in (audi, cdat):
                    body_start, body_end = s[3], s[3] + s[4]
                    self.assertFalse(off < body_end and off + length > body_start,
                                     "read %d+%d touches the body of %s" % (off, length, s[0]))
        # Without --footer nothing in FOOT's body is read either.
        _, _, err = self.info(self.data, "--trace-reads")
        self.assertEqual(sum(n for _, n in self.ranges(err)), 64 + 16 * 8)

    def test_hard_failures_are_rejected(self):
        hard = {"wrong-magic", "version-major-2", "bad-crc", "codec-id-2", "channels-3",
                "payload-off-16-late", "flag-bit-2", "pre-skip-312", "seek-before-chap",
                "two-meta", "sflags-bit0-on-meta", "body-len-past-eof"}
        for name, base, mutate, options, _ in INVALID:
            with self.subTest(name):
                data = build_invalid(self.bases.data[base], mutate, options)
                code, out, _ = self.info(data, "--footer")
                self.assertEqual(code, 2 if name in hard else 0, out)

    def test_soft_defects_are_reported_and_survived(self):
        by_name = {e[0]: e for e in INVALID}

        def defects(name):
            _, base, mutate, options, _ = by_name[name]
            code, out, _ = self.info(build_invalid(self.bases.data[base], mutate, options),
                                     "--footer")
            self.assertEqual(code, 0)
            return out

        self.assertEqual(defects("flag-trsc-without-trsc")["defects"], ["flags-sections"])
        self.assertEqual(defects("core-over-2-mib")["defects"], ["core-bound"])
        self.assertEqual(defects("table-missing-a-section")["defects"], ["footer-table"])

    def test_a_void_footer_exposes_nothing(self):
        # A.13: a reader must not act on records parsed before the fault.
        by_name = {e[0]: e for e in INVALID}
        for name in ("footer-does-not-tile", "footer-repeated-rtag", "end-record-offset",
                     "footer-hash-mismatch"):
            with self.subTest(name):
                _, base, mutate, options, _ = by_name[name]
                code, out, _ = self.info(build_invalid(self.bases.data[base], mutate, options),
                                         "--footer")
                self.assertEqual(code, 0)             # the file itself is still usable
                self.assertEqual(out["footer"], {"status": "void", "records": []})

    def test_compressed_optional_section_is_skipped(self):
        r = Raw(self.data)
        r.section(b"TRSC").sflags |= 1
        code, out, _ = self.info(r.assemble())
        self.assertEqual(code, 0)
        self.assertTrue(next(s for s in out["sections"] if s["tag"] == "TRSC")["unreadable"])


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class NoCrashes(unittest.TestCase):
    """Truncated and corrupt files are rejected without reading out of
    bounds. Under the asan preset a bad read ends the tool with status 99,
    which is not a clean exit."""

    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        cls.data = rich_input().build()

    def check(self, data):
        for tool, flags in (("lfacinfo", ("--footer", "--chapters", "--seek", "0", "--seek",
                                          "1000", "--seek", "5990")),
                            ("lfacinfo", ("--from-end",)),
                            ("lfacconform", ()), ("lfacconform", ("--as-reader",))):
            p = run(tool, self.files.path(data), *flags)
            self.assertIn(p.returncode, CLEAN_EXITS,
                          "%s %s: status %d\n%s" % (tool, flags, p.returncode,
                                                    p.stderr.decode()[-2000:]))

    def test_every_truncation_near_a_boundary(self):
        p = Parsed(self.data)
        cuts = set(range(0, 130))                      # header and the first framing
        for s in p.sections:
            for edge in (s[1], s[3], s[3] + s[4], s[1] + s[5]):
                cuts.update(range(max(0, edge - 3), edge + 4))
        cuts.update(range(len(self.data) - 70, len(self.data)))   # the end record
        for cut in sorted(c for c in cuts if c < len(self.data)):
            with self.subTest(cut=cut):
                self.check(self.data[:cut])

    def test_corrupt_bytes(self):
        rng = random.Random(11)
        p = Parsed(self.data)
        # Every byte of the header, every framing and the whole footer, plus
        # a sample of everything else. Each is set to a value that is large
        # as a length and as an offset.
        targets = set(range(64))
        for s in p.sections:
            targets.update(range(s[1], s[1] + 16))
        targets.update(range(p.foot[0], len(self.data)))
        targets.update(rng.sample(range(len(self.data)), 150))
        for at in sorted(targets):
            for value in (0xFF, 0x00):
                if self.data[at] == value:
                    continue
                with self.subTest(at=at, value=value):
                    bad = bytearray(self.data)
                    bad[at] = value
                    self.check(bytes(bad))

    def test_degenerate_files(self):
        for data in (b"", b"L", b"LFAC", bytes(63), bytes(64), bytes(4096),
                     self.data[:64], b"\xff" * 300):
            with self.subTest(len=len(data)):
                self.check(data)


if __name__ == "__main__":
    unittest.main()
