# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""CHAP and SEEK.

The C writer now derives both, so whole files from the two writers are
compared with nothing handed over. The expected values that do not come
from the Python writer are written out here by hand: the
figures for a 10-hour file, and A.11's formulas applied to small cases.

There are three statements of A.11's formulas in the tree: the Python
writer (lfacgen/seek.py), the C writer (src/seek.c), and lfacconform's
SEEK-ENTRY-EXACT (tools/conform.c), which recomputes every entry without
calling the C writer. This file makes all three meet.
"""

import json
import os
import random
import struct
import subprocess
import tempfile
import unittest

from lfacgen import build, rules, seek
from lfacgen.raw import Raw
from test_lfacgen import Parsed, records
from test_reader import CLEAN_EXITS, ENV, TOOLS, Files
from test_writer import materialize, pack, plain

NOW = rules.ALL


def tool(name, *args):
    return subprocess.run([os.path.join(TOOLS, name), *args], capture_output=True, env=ENV,
                          timeout=300)


def both_writers(inp):
    """Returns (python_file, c_file)."""
    with tempfile.TemporaryDirectory() as d:
        materialize(inp, d)
        python_file = build(d)
        out = os.path.join(d, "c.lfac")
        r = pack(d, out)
        assert r.returncode == 0, r.stderr.decode()
        with open(out, "rb") as f:
            return python_file, f.read()


def program(n_records, duration_ms, quantum_ms, chapters, payload=b"\x08"):
    """A packaging input with n_records records and no optional parts."""
    inp = plain()
    inp.doc["header"].update(duration_ms=duration_ms, quantum_ms=quantum_ms)
    inp.doc["chapters"] = [{"start_ms": s, "depth": d, "title": t} for s, d, t in chapters]
    inp.doc["footer"] = {}
    inp.files["audio.pkts"] = struct.pack("<H", len(payload)) * 0 + (
        struct.pack("<H", len(payload)) + payload) * n_records
    return inp


def random_program(rng):
    """A random valid program. quantum_ms is never 0, since 0 would
    divide by zero."""
    quantum = 20 * rng.choice([1, 1, 2, 5, 10, 25, 50, 100, 137, 1000])
    n = rng.randrange(1, 900)
    if rng.random() < 0.4:
        # Make the quantum divide the duration, so the final entry is the
        # special one: L = N, a packet that does not exist.
        n = max(1, n // (quantum // 20)) * (quantum // 20)
        duration = n * 20
    else:
        # Otherwise the last packet may be full or partly used.
        duration = n * 20 - rng.choice([0, rng.randrange(0, 20)])
    starts = sorted({0} | {rng.randrange(0, duration) for _ in range(rng.randrange(0, 12))})
    chapters, depth = [], 0
    for i, s in enumerate(starts):
        depth = 0 if i == 0 else rng.randrange(0, min(depth + 1, 3) + 1)
        chapters.append((s, depth, "c%d" % i))
    # Sometimes a parent that shares its start with its first child (A.7).
    if rng.random() < 0.3:
        s, d, _ = chapters[-1]
        chapters.append((s, d + 1, "child"))
    inp = plain()
    inp.doc["header"].update(duration_ms=duration, quantum_ms=quantum)
    inp.doc["chapters"] = [{"start_ms": s, "depth": d, "title": t} for s, d, t in chapters]
    inp.doc["footer"] = {}
    inp.files["audio.pkts"] = records(
        [b"\x08" + bytes(rng.randrange(256) for _ in range(rng.randrange(0, 5)))
         for _ in range(n)])
    return inp


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class WritersAgree(unittest.TestCase):
    def test_random_programs(self):
        rng = random.Random(2026)
        files = Files()
        self.addCleanup(files.dir.cleanup)
        divides = 0
        for case in range(60):
            inp = random_program(rng)
            h = inp.doc["header"]
            with self.subTest(case=case, header=h, chapters=inp.doc["chapters"]):
                python_file, c_file = both_writers(inp)
                self.assertEqual(python_file, c_file)
                # lfacconform recomputes every entry independently.
                out = json.loads(tool("lfacconform", "--json", files.path(c_file)).stdout)
                self.assertEqual(out["fail"], [])
                self.assertEqual(out["not_evaluated"], [])
                self.assertEqual(set(out["pass"]), NOW)
                divides += h["duration_ms"] % h["quantum_ms"] == 0
        # Both kinds of final entry were exercised.
        self.assertGreater(divides, 5)
        self.assertLess(divides, 55)

    def test_quantum_of_20(self):
        # The smallest quantum: every packet has an entry, and the first
        # four are clamped at packet 0.
        python_file, c_file = both_writers(program(10, 200, 20, [(0, 0, "a")]))
        self.assertEqual(python_file, c_file)
        _, entries = Parsed(c_file).seek_entries()
        self.assertEqual([(e[1], e[2]) for e in entries],
                         [(0, 0), (-20, 1), (-40, 2), (-60, 3), (-80, 4), (-80, 4), (-80, 4),
                          (-80, 4), (-80, 4), (-80, 4), (-100, 5)])


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class TenHourFigures(unittest.TestCase):
    """The hand-computed figures for a 10-hour file, on files the C writer produced."""

    def c_file(self, inp):
        python_file, c_file = both_writers(inp)
        self.assertEqual(python_file, c_file)
        return Parsed(c_file)

    def test_ten_hours_where_the_quantum_divides_the_duration(self):
        n = 1800000
        p = self.c_file(program(n, 36000000, 2000, [(0, 0, "One")]))
        s = p.section(b"SEEK")
        # 18 001 entries, a 216 020-byte body, a 216 040-byte framed extent:
        # 16 of framing, the body, and 4 of padding.
        quantum, entries = p.seek_entries()
        self.assertEqual((quantum, len(entries)), (2000, 18001))
        self.assertEqual((s[4], s[5]), (216020, 216040))
        self.assertEqual(8 + 12 * len(entries), 216020)
        self.assertEqual(12 * len(entries), 216012)       # the entry array alone
        # Every record is 3 bytes, so record D is at 3 x D.
        self.assertEqual(entries[0], (0, 0, 0, 0))
        self.assertEqual(entries[1], (3 * 96, -80, 4, 0))
        self.assertEqual(entries[17999], (3 * (1799900 - 4), -80, 4, 0))
        # The final entry alone: L = N does not exist, T clamps to N - 1,
        # D = N - 5, and pre_roll is measured from L.
        self.assertEqual(entries[18000], (3 * (n - 5), -100, 5, 0))
        self.assertEqual(sum(1 for e in entries if e[2] == 5), 1)

    def test_ten_hours_where_it_does_not(self):
        n = 1800000
        p = self.c_file(program(n, 35999990, 2000, [(0, 0, "One")]))
        _, entries = p.seek_entries()
        self.assertEqual(len(entries), 18000)
        self.assertEqual(entries[-1], (3 * (1799900 - 4), -80, 4, 0))
        self.assertTrue(all(e[2] <= 4 for e in entries))

    def test_both_clamps(self):
        # Chapters at 2001 (just after an entry's nominal time), 4000 (on
        # one), and 6040.
        p = self.c_file(program(400, 8000, 2000, [(0, 0, "a"), (2001, 0, "b"), (4000, 0, "c"),
                                                  (6040, 0, "d")], payload=b"\xaa\xbb\xcc"))
        _, entries = p.seek_entries()
        self.assertEqual(entries, [
            (0, 0, 0, 0),
            (5 * 96, -80, 4, 0),        # nominal 2000 is still chapter 0
            (5 * 200, 0, 0, 0),         # chapter 2 starts exactly here: no pre-roll
            (5 * 296, -80, 4, 0),       # nominal 6000 is still chapter 2
            (5 * 395, -100, 5, 0),      # nominal 8000 is duration_ms
        ])
        # chapter.seek_entry is the floor of start_ms / quantum_ms (A.7).
        chap = p.body(b"CHAP")
        got, o = [], 4
        for _ in range(struct.unpack_from("<I", chap)[0]):
            start, entry, depth, reserved, title_len = struct.unpack_from("<QIBBH", chap, o)
            got.append((start, entry))
            o += 16 + title_len
        self.assertEqual(got, [(0, 0), (2001, 1), (4000, 2), (6040, 3)])

    def test_pkt_off_is_relative_to_the_body_of_audi(self):
        # Pkt_off resolves to record D at payload_off + 16 +
        # pkt_off, against known record boundaries. This is the check that
        # catches a body-relative versus framing-relative error.
        rng = random.Random(5)
        payloads = [bytes([i % 251]) * rng.randrange(1, 30) for i in range(500)]
        inp = program(1, 10000, 2000, [(0, 0, "a"), (4500, 0, "b")])
        inp.files["audio.pkts"] = records(payloads)
        p = self.c_file(inp)
        boundaries = p.packet_offsets()
        _, entries = p.seek_entries()
        for i, (pkt_off, ts_adjust, pre_roll, _) in enumerate(entries):
            d = (i * 2000 + ts_adjust) // 20
            absolute = p.payload_off + 16 + pkt_off
            self.assertEqual(absolute, p.section(b"AUDI")[3] + boundaries[d])
            # The record found there is record d: its payload is d's.
            plen = struct.unpack_from("<H", p.data, absolute)[0]
            self.assertEqual(p.data[absolute + 2:absolute + 2 + plen], payloads[d])


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class ReaderLookups(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        rng = random.Random(8)
        cls.payloads = [bytes(rng.randrange(256) for _ in range(rng.randrange(1, 25)))
                        for _ in range(700)]
        cls.chapters = [(0, 0, "Opening"), (2001, 0, "Na\u00efve \u65e5\u672c"), (2001, 1, ""),
                        (4000, 1, "Exactly on an entry"), (9999, 0, "Late")]
        inp = program(1, 13990, 2000, cls.chapters)
        inp.files["audio.pkts"] = records(cls.payloads)
        cls.data = inp.build()
        cls.path = cls.files.path(cls.data)
        cls.p = Parsed(cls.data)

    def info(self, *flags):
        r = tool("lfacinfo", "--json", *flags, self.path)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        return json.loads(r.stdout), r.stderr.decode()

    def test_chapters(self):
        out, _ = self.info("--chapters")
        self.assertEqual(out["chapters"]["status"], "ok")
        got = [(c["start_ms"], c["depth"], c["title"].encode("latin-1").decode("utf-8"),
                c["seek_entry"]) for c in out["chapters"]["records"]]
        self.assertEqual(got, [(s, d, t, s // 2000) for s, d, t in self.chapters])

    def test_every_time_seeks_to_the_formula(self):
        offs = self.p.packet_offsets()
        audi_body = self.p.section(b"AUDI")[3]
        starts = [c[0] for c in self.chapters]
        expected = list(seek.entries(13990, 2000, starts, offs))
        times = sorted({0, 1, 19, 20, 1999, 2000, 2001, 2019, 2020, 3999, 4000, 4001, 9999,
                        12000, 13989} | set(range(0, 13990, 777)))
        flags = [x for t in times for x in ("--seek", str(t))]
        out, _ = self.info(*flags)
        for t, got in zip(times, out["seeks"]):
            with self.subTest(t=t):
                i = t // 2000
                pkt_off, ts_adjust, pre_roll = expected[i]
                start_ms = i * 2000 + ts_adjust
                self.assertEqual(got["status"], "ok")
                self.assertEqual(got["entry"], i)
                self.assertEqual(got["record_off"], audi_body + pkt_off)
                self.assertEqual(got["decode_start_ms"], start_ms)
                # The sequence number for the A.6 counter block comes from
                # the entry alone, with no walk from packet 0 (A.11).
                self.assertEqual(got["sequence"], start_ms // 20)
                self.assertEqual(got["pre_roll"], pre_roll)
                # No pre_skip term, though the file's pre_skip is 960.
                self.assertEqual(got["discard_samples"], (t - start_ms) * 48)
                self.assertEqual(self.p.pre_skip, 960)

    def test_a_time_at_or_past_the_end_is_out_of_range(self):
        out, _ = self.info("--seek", "13990", "--seek", "99999999")
        self.assertEqual([s["status"] for s in out["seeks"]],
                         ["time is outside the program"] * 2)

    def test_a_seek_reads_twelve_bytes_of_the_index(self):
        # A.11: one 12-byte read, even over the network. The 8-byte head is
        # read once, however many seeks follow.
        seek_sec = self.p.section(b"SEEK")
        seek_body, seek_end = seek_sec[3], seek_sec[3] + seek_sec[4]
        _, err = self.info("--trace-reads", "--seek", "100", "--seek", "7000", "--seek", "13000")
        reads = [tuple(map(int, line.split()[1:])) for line in err.splitlines()
                 if line.startswith("read ")]
        in_seek = [r for r in reads if seek_body <= r[0] < seek_end]
        self.assertEqual(in_seek, [(seek_body, 8), (seek_body + 8, 12), (seek_body + 8 + 36, 12),
                                   (seek_body + 8 + 72, 12)])
        audi = self.p.section(b"AUDI")
        # And no seek read the payload: a lookup is index arithmetic only.
        self.assertFalse(any(off < audi[3] + audi[4] and off + n > audi[3] for off, n in reads))


# ---- invalid files for the navigation rules -------------------------------------------

def _chap(patch):
    def m(r):
        s = r.section(b"CHAP")
        b = bytearray(s.body)
        patch(b)
        s.body = bytes(b)
    return m


def _seek(patch):
    def m(r):
        s = r.section(b"SEEK")
        b = bytearray(s.body)
        patch(b, r)
        s.body = bytes(b)
    return m


def _record_off(body, k):
    o = 4
    for _ in range(k):
        o += 16 + struct.unpack_from("<H", body, o + 14)[0]
    return o


def _start(k, value):
    return lambda b: struct.pack_into("<Q", b, _record_off(b, k), value)


def _depth(k, value):
    return lambda b: b.__setitem__(_record_off(b, k) + 12, value)


def _chap_reserved(b):
    b[_record_off(b, 1) + 13] = 1


def _chap_seek_entry(b):
    o = _record_off(b, 2) + 8
    struct.pack_into("<I", b, o, struct.unpack_from("<I", b, o)[0] + 1)


def _chap_count_zero(b):
    struct.pack_into("<I", b, 0, 0)


def _chap_count_huge(b):
    struct.pack_into("<I", b, 0, 0xFFFFFFFF)


def _chap_title_bad(b):
    o = _record_off(b, 1) + 16
    b[o] = 0xFF


def _quantum(value):
    return lambda b, r: struct.pack_into("<I", b, 0, value)


def _count_short(b, r):
    struct.pack_into("<I", b, 4, struct.unpack_from("<I", b, 4)[0] - 1)
    del b[-12:]


def _count_long_no_body(b, r):
    struct.pack_into("<I", b, 4, struct.unpack_from("<I", b, 4)[0] + 1)


def _final_pre_roll_4(b, r):
    b[-2] = 4


def _unclamped_entry_2(b, r):
    # Entry 2's nominal time is 4000, where chapter 2 starts at packet 200.
    # Written as if there were no chapter clamp: D = 196.
    offs = Parsed(r.assemble()).packet_offsets()
    struct.pack_into("<QhB", b, 8 + 24, offs[196], -80, 4)


def _all_pkt_off_16_late(b, r):
    for i in range(struct.unpack_from("<I", b, 4)[0]):
        o = 8 + 12 * i
        struct.pack_into("<Q", b, o, struct.unpack_from("<Q", b, o)[0] + 16)


def _pkt_off_past_end(b, r):
    struct.pack_into("<Q", b, 8 + 12, len(r.section(b"AUDI").body))


def _ts_adjust_wrong(b, r):
    struct.pack_into("<h", b, 8 + 12 + 8, -60)


def _seek_reserved(b, r):
    b[8 + 12 + 11] = 1


INVALID_NAV = [
    ("chap-record-0-at-5", _chap(_start(0, 5)), ["CHAP-RECORDS-VALID"]),
    ("chap-out-of-order", _chap(_start(1, 4500)), ["CHAP-RECORDS-VALID"]),
    ("chap-last-at-duration", _chap(_start(2, 6000)), ["CHAP-RECORDS-VALID"]),
    ("chap-same-start-same-depth", _chap(_start(1, 0)), ["CHAP-RECORDS-VALID"]),
    ("chap-depth-without-parent", _chap(_depth(1, 2)), ["CHAP-RECORDS-VALID"]),
    ("chap-count-zero", _chap(_chap_count_zero), ["CHAP-RECORDS-VALID"]),
    ("chap-count-beyond-the-body", _chap(_chap_count_huge), ["CHAP-RECORDS-VALID"]),
    ("chap-residue", _chap(lambda b: b.extend(b"\x00")), ["CHAP-RECORDS-VALID"]),
    ("chap-seek-entry-off-by-one", _chap(_chap_seek_entry), ["CHAP-SEEK-ENTRY"]),
    ("seek-quantum-0", _seek(_quantum(0)), ["SEEK-QUANTUM-VALID"]),
    ("seek-quantum-30", _seek(_quantum(30)), ["SEEK-QUANTUM-VALID"]),
    ("seek-entry-count-one-short", _seek(_count_short), ["SEEK-BODY-CONSISTENT"]),
    ("seek-entry-count-without-the-entry", _seek(_count_long_no_body),
     ["SEEK-BODY-CONSISTENT"]),
    ("seek-final-entry-pre-roll-4", _seek(_final_pre_roll_4), ["SEEK-ENTRY-EXACT"]),
    ("seek-entry-not-clamped-at-a-chapter", _seek(_unclamped_entry_2), ["SEEK-ENTRY-EXACT"]),
    ("seek-ts-adjust-wrong", _seek(_ts_adjust_wrong), ["SEEK-ENTRY-EXACT"]),
    # Entry 0 must be at 0, so shifting every offset also breaks the bounds
    # rule's second clause.
    ("seek-every-pkt-off-16-late", _seek(_all_pkt_off_16_late),
     ["SEEK-ENTRY-EXACT", "SEEK-PKTOFF-BOUNDS"]),
    ("seek-pkt-off-past-the-end", _seek(_pkt_off_past_end),
     ["SEEK-ENTRY-EXACT", "SEEK-PKTOFF-BOUNDS"]),
    ("chap-reserved-byte", _chap(_chap_reserved), ["RESERVED-ZERO"]),
    ("seek-reserved-byte", _seek(_seek_reserved), ["RESERVED-ZERO"]),
    ("chap-title-invalid-utf8", _chap(_chap_title_bad), ["TEXT-UTF8"]),
]


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class M3Rules(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = Files()
        # 300 packets, 6000 ms, so the quantum divides the duration and the
        # final entry is the special one. Chapters at 0, 2000 and 4000, so
        # entries 1 and 2 are clamped.
        cls.base = program(300, 6000, 2000, [(0, 0, "One"), (2000, 0, "Two"),
                                             (4000, 0, "Three")]).build()

    def conform(self, data):
        p = tool("lfacconform", "--json", self.files.path(data))
        self.assertIn(p.returncode, CLEAN_EXITS, p.stderr.decode())
        return json.loads(p.stdout)

    def test_the_base_file_has_the_cases(self):
        _, entries = Parsed(self.base).seek_entries()
        self.assertEqual([(e[1], e[2]) for e in entries], [(0, 0), (0, 0), (0, 0), (-100, 5)])
        self.assertEqual(self.conform(self.base)["verdict"], "conforming")

    def test_invalid_files(self):
        covered = set()
        for name, mutate, must_fail in INVALID_NAV:
            with self.subTest(name):
                r = Raw(self.base)
                mutate(r)
                out = self.conform(r.assemble())
                failed = {f["rule"] for f in out["fail"]}
                unevaluated = {n["rule"] for n in out["not_evaluated"]}
                self.assertEqual(failed, set(must_fail), out["fail"])
                self.assertEqual(unevaluated, rules.not_evaluated(must_fail, NOW),
                                 out["not_evaluated"])
                covered.update(must_fail)
        self.assertTrue(set(rules.GROUPS["navigation"]) <= covered)

    def test_a_bad_quantum_blocks_what_divides_by_it(self):
        # A quantum_ms of 0 fails SEEK-QUANTUM-VALID and
        # leaves these four not evaluated.
        r = Raw(self.base)
        _seek(_quantum(0))(r)
        out = self.conform(r.assemble())
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         {"SEEK-BODY-CONSISTENT", "SEEK-ENTRY-EXACT", "SEEK-PKTOFF-BOUNDS",
                          "CHAP-SEEK-ENTRY"})

    def test_the_reader_refuses_to_seek_a_bad_index(self):
        for name, mutate in (("quantum-0", _seek(_quantum(0))), ("quantum-30", _seek(_quantum(30))),
                             ("count-short", _seek(_count_short)),
                             ("pkt-off-past-end", _seek(_pkt_off_past_end))):
            with self.subTest(name):
                r = Raw(self.base)
                mutate(r)
                p = tool("lfacinfo", "--json", "--seek", "2500", self.files.path(r.assemble()))
                self.assertEqual(p.returncode, 0)        # the file opens
                self.assertEqual(json.loads(p.stdout)["seeks"][0]["status"],
                                 "SEEK index is inconsistent")

    def test_the_reader_refuses_a_broken_chapter_table(self):
        for name, mutate in (("count-zero", _chap(_chap_count_zero)),
                             ("count-huge", _chap(_chap_count_huge)),
                             ("residue", _chap(lambda b: b.extend(b"\x00")))):
            with self.subTest(name):
                r = Raw(self.base)
                mutate(r)
                p = tool("lfacinfo", "--json", "--chapters", self.files.path(r.assemble()))
                self.assertEqual(p.returncode, 0)
                self.assertEqual(json.loads(p.stdout)["chapters"],
                                 {"status": "bad", "records": []})


if __name__ == "__main__":
    unittest.main()
