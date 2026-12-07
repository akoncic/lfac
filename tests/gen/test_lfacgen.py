# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Tests for the Python writer.

The expected values here come from the addendum and from published test
vectors, and are written out by hand: A.6's and A.8's known-answer vectors,
the hand-computed figures for a 10-hour file, the worked example in packaging-input.md, and
FIPS-197. The file is parsed by a small reader in this module that shares
no code with the writer's layout functions, so a layout mistake cannot
cancel itself out.

Run: python -m unittest discover -s tests/gen
"""

import copy
import json
import os
import random
import struct
import tempfile
import unittest
import zlib

import xxhash
import zstandard
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from lfacgen import Rejected, build, cbor, chunks, seek, varint, zframe
from lfacgen.errors import RULE, SCHEMA, UNREPRESENTABLE

KAT_KEY = bytes(range(16))                       # A.6
KAT_NONCE = bytes.fromhex("a0a1a2a3a4a5a6a7")    # A.6


def xxh(data):
    return xxhash.xxh64_intdigest(bytes(data), seed=0)


def aes_block(key, block):
    enc = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
    return enc.update(block) + enc.finalize()


def records(payloads):
    return b"".join(struct.pack("<H", len(p)) + p for p in payloads)


# An Opus TOC byte for one 20 ms SILK narrowband mono frame: config 1,
# mono, frame count code 0. A writer never looks inside a payload, but
# AUDI-FRAME-DURATION does, and it reads only this byte. Stand-in payloads
# start with it so that files built from them conform.
TOC_20MS = b"\x08"


def plain_payloads(n, seed=7):
    rng = random.Random(seed)
    return [TOC_20MS + bytes(rng.randrange(256) for _ in range(rng.randrange(0, 39)))
            for _ in range(n)]


class Input:
    """A packaging input on disk, built from a dict and a set of files."""

    def __init__(self, doc, files):
        self.doc, self.files = copy.deepcopy(doc), dict(files)

    def build(self, **options):
        with tempfile.TemporaryDirectory() as d:
            for name, data in self.files.items():
                with open(os.path.join(d, name), "wb") as f:
                    f.write(data)
            with open(os.path.join(d, "input.json"), "w", encoding="utf-8") as f:
                json.dump(self.doc, f)
            return build(d, **options)


def span_chunk_of_raw_len(raw_len):
    """A transcript chunk whose decompressed length is exactly raw_len."""
    overhead = len(chunks.span_stream([(0, 1500, "", [])], word_level=False))
    # text_len is one byte below 128 and two from there, hence the retry.
    for text_len in (raw_len - overhead, raw_len - overhead - 1):
        raw = chunks.span_stream([(0, 1500, "x" * text_len, [])], word_level=False)
        if len(raw) == raw_len:
            return chunks.compress(raw)
    raise AssertionError("cannot hit raw_len %d" % raw_len)


def example_input():
    """The worked example at the end of docs/packaging-input.md."""
    doc = {
        "packaging_input_version": 1,
        "header": {"channels": 1, "pre_skip": 960, "duration_ms": 5995, "quantum_ms": 2000},
        "meta": {
            "title": "Example",
            "authors": ["A. Writer"],
            "language": "en",
            "loudness": {"i_lufs": -18.0, "lra": 6.5, "tp_dbfs": -1.2},
            "cover_thumb": "thumb.jpg",
        },
        "chapters": [
            {"start_ms": 0, "depth": 0, "title": "One"},
            {"start_ms": 3020, "depth": 0, "title": "Two"},
        ],
        "audio": {"packets": "audio.pkts"},
        "protection": {
            "key_granularity": "title",
            "elect_chunk_encryption": {"trsc": False, "sync": False},
            "protect": None,
        },
        "transcript": {"granularity": 1,
                       "chunks": [{"path": "trsc-0.zst", "raw_len": 412}, None]},
        "footer": {"total_samples": 287731,
                   "pause_map": {"min_pause_ms": 150, "entries": [[2800, 400]]}},
    }
    files = {
        "audio.pkts": records(plain_payloads(300)),
        "thumb.jpg": b"\xff\xd8 stand-in for a thumbnail \xff\xd9",
        "trsc-0.zst": span_chunk_of_raw_len(412),
    }
    return Input(doc, files)


class Parsed:
    """An independent reader: just enough to check what the writer wrote."""

    def __init__(self, data):
        self.data = data
        (self.magic, self.major, self.minor, self.flags, self.codec, self.channels,
         self.pre_skip, self.duration_ms, self.seek_off, self.payload_off, self.footer_off,
         self.first_off, self.nonce, self.crc) = struct.unpack_from(
             "<4sBBHBBHQQQQQ8sI", data, 0)
        self.sections = []   # (tag, offset, sflags, body_off, body_len, framed_len)
        off = self.first_off
        while True:
            tag, sflags, body_len = struct.unpack_from("<4sIQ", data, off)
            if tag == b"FOOT":
                self.foot = (off, off + 16, body_len)
                break
            framed = 16 + body_len + (-body_len % 8)
            self.sections.append((tag, off, sflags, off + 16, body_len, framed))
            off += framed
        self.records = []    # (rtag, header_off, body_off, rlen)
        o, end = self.foot[1], self.foot[1] + self.foot[2]
        while o < end:
            rtag, reserved, rlen = struct.unpack_from("<BBI", data, o)
            assert reserved == 0
            self.records.append((rtag, o, o + 6, rlen))
            o += 6 + rlen
        assert o == end == len(data)

    def section(self, tag):
        return next(s for s in self.sections if s[0] == tag)

    def body(self, tag):
        s = self.section(tag)
        return self.data[s[3]:s[3] + s[4]]

    def record(self, rtag):
        r = next(r for r in self.records if r[0] == rtag)
        return self.data[r[2]:r[2] + r[3]]

    def seek_entries(self):
        body = self.body(b"SEEK")
        quantum, count = struct.unpack_from("<II", body, 0)
        assert len(body) == 8 + 12 * count
        return quantum, [struct.unpack_from("<QhBB", body, 8 + 12 * i) for i in range(count)]

    def packet_offsets(self):
        body, offs, o = self.body(b"AUDI"), [], 0
        while o < len(body):
            offs.append(o)
            o += 2 + struct.unpack_from("<H", body, o)[0]
        return offs


class ExampleFile(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.inp = example_input()
        cls.data = cls.inp.build()
        cls.p = Parsed(cls.data)

    def test_header(self):
        p = self.p
        self.assertEqual((p.magic, p.major, p.minor, p.codec, p.channels, p.pre_skip),
                         (b"LFAC", 1, 0, 1, 1, 960))
        self.assertEqual(p.flags, 0b0010)                 # transcript only
        self.assertEqual(p.duration_ms, 5995)
        self.assertEqual(p.first_off, 0x40)
        self.assertEqual(p.nonce, bytes(8))
        self.assertEqual(p.crc, zlib.crc32(self.data[:0x3C]))
        self.assertEqual(p.seek_off, p.section(b"SEEK")[1])
        self.assertEqual(p.payload_off, p.section(b"AUDI")[1])
        self.assertEqual(p.footer_off, p.foot[0])

    def test_section_order_and_alignment(self):
        self.assertEqual([s[0] for s in self.p.sections],
                         [b"META", b"PROT", b"CHAP", b"TRSC", b"SEEK", b"AUDI", b"CDAT"])
        for tag, off, sflags, body_off, body_len, framed in self.p.sections:
            self.assertEqual(off % 8, 0)
            self.assertEqual(sflags, 0)
            pad = self.data[body_off + body_len:off + framed]
            self.assertEqual(pad, bytes(len(pad)))

    def test_meta_bytes(self):
        # Written out by hand. Keys sort by encoded form, so shorter keys
        # come first: title, authors, language, loudness, cover_thumb. Every
        # float is binary64 (A.5, D1).
        f64 = lambda x: b"\xfb" + struct.pack(">d", x)
        thumb = self.inp.files["thumb.jpg"]
        expected = (
            b"\xa5"
            b"\x65title" b"\x67Example"
            b"\x67authors" b"\x81" b"\x69A. Writer"
            b"\x68language" b"\x62en"
            b"\x68loudness" b"\xa3"
            b"\x63lra" + f64(6.5) +
            b"\x66i_lufs" + f64(-18.0) +
            b"\x67tp_dbfs" + f64(-1.2) +
            b"\x6bcover_thumb" + bytes([0x58, len(thumb)]) + thumb)
        self.assertEqual(self.p.body(b"META"), expected)

    def test_prot_is_zeroed(self):
        # scheme 0, per-title, key_count 1, one zeroed 16-byte slot (A.6).
        self.assertEqual(self.p.body(b"PROT"),
                         struct.pack("<BBHHH", 0, 0, 0, 1, 0) + bytes(16))

    def test_chap(self):
        body = self.p.body(b"CHAP")
        self.assertEqual(body, struct.pack("<I", 2)
                         + struct.pack("<QIBBH", 0, 0, 0, 0, 3) + b"One"
                         + struct.pack("<QIBBH", 3020, 1, 0, 0, 3) + b"Two")

    def test_seek(self):
        quantum, entries = self.p.seek_entries()
        offs = self.p.packet_offsets()
        self.assertEqual(len(offs), 300)
        self.assertEqual(quantum, 2000)
        # Entry 1: nominal 2000 ms is in chapter 0, so D = 100 - 4 = 96.
        # Entry 2: nominal 4000 ms is in chapter 1, which starts at packet
        # 151, so D = max(151, 196) = 196.
        self.assertEqual(entries, [(0, 0, 0, 0), (offs[96], -80, 4, 0), (offs[196], -80, 4, 0)])

    def test_transcript_and_cdat(self):
        trsc = self.p.body(b"TRSC")
        cdat = self.p.section(b"CDAT")
        chunk = self.inp.files["trsc-0.zst"]
        self.assertEqual(trsc[:8], struct.pack("<IB3x", 2, 1))
        self.assertEqual(struct.unpack_from("<QII", trsc, 8), (cdat[3], len(chunk), 412))
        self.assertEqual(trsc[24:40], bytes(16))          # chapter 1 has no chunk
        self.assertEqual(self.p.body(b"CDAT"), chunk)     # the body ends with the chunk
        self.assertEqual(chunk[:4], bytes.fromhex("28b52ffd"))

    def test_footer(self):
        p = self.p
        # Ascending rtag, end record last (A.13). No 0x03 or 0x04 here.
        self.assertEqual([r[0] for r in p.records], [0x01, 0x02, 0x05, 0x06, 0x00])
        self.assertEqual(self.data[-24:-16], b"LFACEND.")
        end = p.records[-1]
        self.assertEqual(end[3], 24)
        self.assertEqual(end[1], len(self.data) - 30)
        foot_off, footer_hash = struct.unpack_from("<QQ", self.data, end[2] + 8)
        self.assertEqual(foot_off, p.footer_off)
        self.assertEqual(footer_hash, xxh(self.data[p.footer_off:end[1]]))

        rec01 = p.record(0x01)
        self.assertEqual(struct.unpack_from("<H", rec01)[0], len(p.sections))
        for i, (tag, off, _, _, _, framed) in enumerate(p.sections):
            self.assertEqual(struct.unpack_from("<4sQQ", rec01, 2 + 20 * i), (tag, off, framed))

        rec02 = p.record(0x02)
        self.assertEqual(len(rec02), 10 + 12 * len(p.sections))
        self.assertEqual(struct.unpack_from("<QH", rec02),
                         (xxh(self.data[:p.footer_off]), len(p.sections)))
        for i, (tag, off, _, _, _, framed) in enumerate(p.sections):
            self.assertEqual(struct.unpack_from("<4sQ", rec02, 10 + 12 * i),
                             (tag, xxh(self.data[off:off + framed])))

        self.assertEqual(p.record(0x05), struct.pack("<Q", 287731))
        self.assertEqual(p.record(0x06), struct.pack("<HHIII", 150, 0, 1, 2800, 400))

    def test_same_input_same_bytes(self):
        self.assertEqual(self.inp.build(), self.data)

    def test_duration_6000_is_rejected(self):
        # packaging-input.md: it still fits the record count, but it is no
        # longer the ceiling of total_samples / 48.
        inp = example_input()
        inp.doc["header"]["duration_ms"] = 6000
        with self.assertRaises(Rejected) as cm:
            inp.build()
        self.assertEqual(cm.exception.cls, RULE)


class SeekFormulas(unittest.TestCase):
    def test_ten_hours_quantum_divides(self):
        # 10 h at 2000 ms gives 18 001 entries, and the final
        # entry alone carries pre_roll 5 and ts_adjust_ms -100.
        n = 1800000
        offsets = [3 * i for i in range(n)]               # every record is 3 bytes
        body = seek.body(36000000, 2000, [0], offsets)
        self.assertEqual(len(body), 216020)
        self.assertEqual(16 + len(body) + (-len(body) % 8), 216040)
        self.assertEqual(struct.unpack_from("<II", body), (2000, 18001))
        entry = lambda i: struct.unpack_from("<QhBB", body, 8 + 12 * i)
        self.assertEqual(entry(0), (0, 0, 0, 0))
        self.assertEqual(entry(1), (3 * 96, -80, 4, 0))
        self.assertEqual(entry(17999), (3 * (1799900 - 4), -80, 4, 0))
        self.assertEqual(entry(18000), (3 * (n - 5), -100, 5, 0))

    def test_quantum_does_not_divide(self):
        # 20 ms short of 10 h: the last entry is an ordinary one.
        n = 1800000
        offsets = [3 * i for i in range(n)]
        got = list(seek.entries(35999990, 2000, [0], offsets))
        self.assertEqual(len(got), 18000)
        self.assertEqual(got[-1], (3 * (1799900 - 4), -80, 4))

    def test_chapter_clamp(self):
        offsets = [5 * i for i in range(400)]
        got = list(seek.entries(8000, 2000, [0, 2001, 4000, 6040], offsets))
        # Entry 1, nominal 2000: still chapter 0 (chapter 1 starts at 2001).
        self.assertEqual(got[1], (5 * 96, -80, 4))
        # Entry 2, nominal 4000: chapter 2 starts exactly there at packet
        # 200, so there is no pre-roll at all.
        self.assertEqual(got[2], (5 * 200, 0, 0))
        # Entry 3, nominal 6000: chapter 2 still (chapter 3 starts at 6040).
        self.assertEqual(got[3], (5 * 296, -80, 4))
        # Entry 4, nominal 8000 equals duration_ms: L = N = 400, T = 399,
        # chapter 3 starts at packet 302, D = 395, pre_roll 5.
        self.assertEqual(got[4], (5 * 395, -100, 5))

    def test_clamp_at_packet_zero_under_a_small_quantum(self):
        offsets = [5 * i for i in range(10)]
        got = list(seek.entries(200, 20, [0], offsets))
        self.assertEqual([(g[1], g[2]) for g in got[:6]],
                         [(0, 0), (-20, 1), (-40, 2), (-60, 3), (-80, 4), (-80, 4)])

    def test_ten_hour_file_sizes(self):
        # The same figures through the whole writer: SEEK's framed extent in
        # FOOT record 0x01 is 216 040, and AUDI stays on an 8-byte boundary.
        doc = example_input().doc
        doc["header"].update(duration_ms=36000000, quantum_ms=2000)
        doc["chapters"] = [{"start_ms": 0, "depth": 0, "title": "One"}]
        del doc["transcript"], doc["meta"]["cover_thumb"]
        doc["footer"] = {}
        data = Input(doc, {"audio.pkts": b"\x01\x00\xaa" * 1800000}).build()
        p = Parsed(data)
        s = p.section(b"SEEK")
        self.assertEqual((s[4], s[5]), (216020, 216040))
        self.assertEqual(p.payload_off % 8, 0)
        self.assertEqual(p.seek_entries()[1][-1], (3 * (1800000 - 5), -100, 5, 0))


def protected_doc(doc, scheme="full", subsample=None, per_chapter_keys=None):
    doc = copy.deepcopy(doc)
    keys = per_chapter_keys or [{"key_id": "11" * 16, "key": KAT_KEY.hex()}]
    protect = {"scheme": scheme, "nonce": KAT_NONCE.hex(), "keys": keys}
    if subsample is not None:
        protect["subsample_enc_len"] = subsample
    doc["protection"]["protect"] = protect
    if per_chapter_keys:
        doc["protection"]["key_granularity"] = "chapter"
    return doc


class AudioVector(unittest.TestCase):
    """A.6: key 00..0F, nonce A0..A7, s = 593 096, payload 00..27."""

    CIPHERTEXT = bytes.fromhex(
        "98b21f94dfee8adb06d7cdb53d161a3e"
        "28efa77ddc60dba1898632cb2c88ff87"
        "86323bffcbacf97a")
    S = 593096

    @classmethod
    def setUpClass(cls):
        doc = example_input().doc
        n = cls.S + 1
        doc["header"].update(duration_ms=n * 20)
        doc["chapters"] = [{"start_ms": 0, "depth": 0, "title": "One"}]
        del doc["transcript"], doc["meta"]["cover_thumb"]
        doc["footer"] = {}
        cls.doc = doc
        cls.files = {"audio.pkts": b"\x01\x00\xaa" * cls.S + records([bytes(range(40))])}

    def last_payload(self, data):
        p = Parsed(data)
        body = p.body(b"AUDI")
        self.assertEqual(body[-42:-40], struct.pack("<H", 40))   # plen stays cleartext
        return body[-40:]

    def test_full_packet(self):
        data = Input(protected_doc(self.doc), self.files).build()
        self.assertEqual(self.last_payload(data), self.CIPHERTEXT)

    def test_subsample_16(self):
        # A.6: the first 16 bytes are the same and the other 24 stay clear.
        data = Input(protected_doc(self.doc, "subsample", 16), self.files).build()
        self.assertEqual(self.last_payload(data),
                         self.CIPHERTEXT[:16] + bytes(range(16, 40)))


class ChunkVectorsAndConfinement(unittest.TestCase):
    """A.8's four chunk vectors, and the confinement of the difference
    between a canonical file and its protected form."""

    @classmethod
    def setUpClass(cls):
        rng = random.Random(3)
        big = rng.randbytes(1300000)                  # does not compress: over 1 MiB on disk
        doc = example_input().doc
        doc["chapters"] = [{"start_ms": 1000 * k + (7 if k else 0), "depth": 0,
                            "title": "c%d" % k} for k in range(4)]
        doc["transcript"] = {"granularity": 1, "chunks": [
            {"path": "t0.zst", "raw_len": 20}, None, None,
            {"path": "t3.zst", "raw_len": len(big)}]}
        edition = lambda i, files: {
            "edition_id": "ed-%d" % i, "locator_scheme": 1, "anchor_granularity": 1,
            "content_hash": "%02x" % i * 32, "chunks": files}
        doc["sync"] = [
            edition(0, [{"path": "s0.zst", "raw_len": 30}, None, None, None]),
            edition(1, [None, None, None, {"path": "s1.zst", "raw_len": 40}])]
        doc["protection"]["elect_chunk_encryption"] = {"trsc": True, "sync": True}
        files = {
            "audio.pkts": records(plain_payloads(300)),
            "thumb.jpg": b"thumb",
            "t0.zst": chunks.compress(b"t" * 20),
            "t3.zst": chunks.compress(big),
            "s0.zst": chunks.compress(b"s" * 30),
            "s1.zst": chunks.compress(b"u" * 40),
        }
        cls.files = files
        cls.doc = doc
        cls.clear = Input(doc, files).build()
        cls.prot = Input(protected_doc(doc), files).build()
        cls.pc, cls.pp = Parsed(cls.clear), Parsed(cls.prot)

    def descriptor(self, p, tag_body_off):
        return struct.unpack_from("<QII", p.data, tag_body_off)

    def trsc_desc(self, p, k):
        return self.descriptor(p, p.section(b"TRSC")[3] + 8 + 16 * k)

    def sync_desc(self, p, edition, k):
        # Descriptor walk (A.9): 40 + edition_id_len + 16 x chapter_count.
        off = p.section(b"SYNC")[3] + 8
        for _ in range(edition):
            id_len = struct.unpack_from("<H", p.data, off + 2)[0]
            off += 40 + id_len + 16 * 4
        id_len = struct.unpack_from("<H", p.data, off + 2)[0]
        return self.descriptor(p, off + 40 + id_len + 16 * k)

    def keystream(self, chunk_off, at, n=16):
        a = self.clear[chunk_off + at:chunk_off + at + n]
        b = self.prot[chunk_off + at:chunk_off + at + n]
        return bytes(x ^ y for x, y in zip(a, b))

    def test_chunk_vectors(self):
        off, comp_len, _ = self.trsc_desc(self.pc, 3)
        self.assertGreater(comp_len, 1048576 + 16)
        self.assertEqual(self.keystream(off, 0),
                         bytes.fromhex("a7d5cdf078d249555bcee69676803fdc"))
        self.assertEqual(self.keystream(off, 1048560),
                         bytes.fromhex("922d4f932635f2d6ee8a2e1bd8df9fea"))
        self.assertEqual(self.keystream(off, 1048576),
                         bytes.fromhex("5935fcc2987d2db0c0c632705b4b1cf8"))
        s_off, _, _ = self.sync_desc(self.pc, 1, 3)
        self.assertEqual(self.keystream(s_off, 0),
                         bytes.fromhex("8a761530c9cd801ccf170608596e2924"))

    def test_second_megabyte_does_not_reuse_the_first(self):
        # The two wrong answers A.8 names: j wrapping repeats the offset-0
        # keystream, and a carry out of j gives chapter 4's.
        off, _, _ = self.trsc_desc(self.pc, 3)
        self.assertNotEqual(self.keystream(off, 1048576), self.keystream(off, 0))
        self.assertNotEqual(self.keystream(off, 1048576),
                            bytes.fromhex("986562ad2f46303d9dcd8971b2d69115"))

    def test_chunk_order_and_tiling(self):
        # A.12: ascending chapter, transcript first, then editions in order.
        p = self.pc
        cdat = p.section(b"CDAT")
        order = [self.trsc_desc(p, 0), self.sync_desc(p, 0, 0),
                 self.trsc_desc(p, 3), self.sync_desc(p, 1, 3)]
        cursor = cdat[3]
        for chunk_off, comp_len, _ in order:
            pad = -cursor % 8
            self.assertEqual(self.clear[cursor:cursor + pad], bytes(pad))
            self.assertEqual(chunk_off, cursor + pad)
            cursor = chunk_off + comp_len
        self.assertEqual(cursor, cdat[3] + cdat[4])       # the body ends with the last chunk
        self.assertEqual(self.trsc_desc(p, 1), (0, 0, 0))

    def test_sflags_carry_the_election_in_both_files(self):
        for p in (self.pc, self.pp):
            self.assertEqual(p.section(b"TRSC")[2], 2)
            self.assertEqual(p.section(b"SYNC")[2], 2)
        # Unprotected, the election is recorded and the chunks are clear.
        off, _, _ = self.trsc_desc(self.pc, 0)
        self.assertEqual(self.clear[off:off + 4], bytes.fromhex("28b52ffd"))
        self.assertNotEqual(self.prot[off:off + 4], bytes.fromhex("28b52ffd"))

    def test_difference_is_confined(self):
        clear, prot, pc = self.clear, self.prot, self.pc
        self.assertEqual(len(clear), len(prot))
        allowed = set()
        allowed.update(range(0x06, 0x08))                 # header flags
        allowed.update(range(0x34, 0x40))                 # enc_nonce and crc32
        prot_body = pc.section(b"PROT")[3]
        allowed.add(prot_body)                            # scheme
        allowed.update(range(prot_body + 2, prot_body + 4))      # subsample_enc_len
        allowed.update(range(prot_body + 8, prot_body + 24))     # key_ids
        audi = pc.section(b"AUDI")[3]
        for o in pc.packet_offsets():
            plen = struct.unpack_from("<H", clear, audi + o)[0]
            allowed.update(range(audi + o + 2, audi + o + 2 + plen))   # payload, not plen
        for d in (self.trsc_desc(pc, 0), self.trsc_desc(pc, 3),
                  self.sync_desc(pc, 0, 0), self.sync_desc(pc, 1, 3)):
            allowed.update(range(d[0], d[0] + d[1]))      # comp_len bytes at chunk_off
        r2 = next(r for r in pc.records if r[0] == 0x02)
        allowed.update(range(r2[2], r2[2] + r2[3]))       # record 0x02's body
        allowed.update(range(len(clear) - 8, len(clear)))  # the footer hash

        differing = {i for i in range(len(clear)) if clear[i] != prot[i]}
        self.assertTrue(differing <= allowed, sorted(differing - allowed)[:8])

    def test_every_field_changed_to_its_value(self):
        # Confinement alone is satisfied by a protect that does nothing.
        pp = self.pp
        self.assertEqual(pp.flags & 1, 1)
        self.assertEqual(self.pc.flags & 1, 0)
        self.assertEqual(pp.nonce, KAT_NONCE)
        self.assertEqual(pp.crc, zlib.crc32(self.prot[:0x3C]))
        self.assertEqual(pp.body(b"PROT"),
                         struct.pack("<BBHHH", 1, 0, 0, 1, 0) + bytes.fromhex("11" * 16))
        self.assertNotEqual(pp.body(b"AUDI"), self.pc.body(b"AUDI"))

    def test_protected_checksums_verify(self):
        # Recomputed from the protected file's own bytes (A.6 steps 6, 7).
        p, data = self.pp, self.prot
        rec02 = p.record(0x02)
        self.assertEqual(struct.unpack_from("<Q", rec02)[0], xxh(data[:p.footer_off]))
        for i, (tag, off, _, _, _, framed) in enumerate(p.sections):
            self.assertEqual(struct.unpack_from("<4sQ", rec02, 10 + 12 * i),
                             (tag, xxh(data[off:off + framed])))
        end = p.records[-1]
        self.assertEqual(struct.unpack_from("<Q", data, end[2] + 16)[0],
                         xxh(data[p.footer_off:end[1]]))


class PerChapterKeys(unittest.TestCase):
    def test_key_changes_at_the_packet_lattice(self):
        # A.6: key_ids[k] covers P(k) <= s < P(k+1), with P(k) the floor of
        # start_ms / 20. Chapter 1 starts at 1007 ms, so packet 50 belongs
        # to it although the packet begins at 1000 ms.
        doc = example_input().doc
        doc["chapters"] = [{"start_ms": 0, "depth": 0, "title": "a"},
                           {"start_ms": 1007, "depth": 0, "title": "b"},
                           {"start_ms": 1007, "depth": 1, "title": "b.1"},   # empty-span parent
                           {"start_ms": 3000, "depth": 0, "title": "c"}]
        del doc["transcript"]
        doc["protection"]["key_granularity"] = "chapter"
        keys = [bytes([0x40 + k]) * 16 for k in range(4)]
        key_docs = [{"key_id": ("%02x" % k) * 16, "key": keys[k].hex()} for k in range(4)]
        files = {"audio.pkts": records(plain_payloads(300)), "thumb.jpg": b"t"}
        clear = Parsed(Input(doc, files).build())
        prot = Parsed(Input(protected_doc(doc, per_chapter_keys=key_docs), files).build())

        self.assertEqual(prot.body(b"PROT")[:8], struct.pack("<BBHHH", 1, 1, 0, 4, 0))
        self.assertEqual(clear.body(b"PROT"), struct.pack("<BBHHH", 0, 1, 0, 4, 0) + bytes(64))

        ca, pa = clear.body(b"AUDI"), prot.body(b"AUDI")
        offs = clear.packet_offsets()

        def decrypts_with(s, k):
            plen = struct.unpack_from("<H", ca, offs[s])[0]
            stream = b"".join(
                aes_block(keys[k], KAT_NONCE + s.to_bytes(6, "big") + j.to_bytes(2, "big"))
                for j in range(-(-plen // 16)))
            cipher = pa[offs[s] + 2:offs[s] + 2 + plen]
            return bytes(c ^ x for c, x in zip(cipher, stream)) == ca[offs[s] + 2:offs[s] + 2 + plen]

        self.assertTrue(decrypts_with(49, 0))
        # Chapters 1 and 2 both start at packet 50. Chapter 1's span is
        # empty, so the packet is under chapter 2's key.
        self.assertTrue(decrypts_with(50, 2))
        self.assertFalse(decrypts_with(50, 0))
        self.assertTrue(decrypts_with(149, 2))
        self.assertTrue(decrypts_with(150, 3))
        self.assertTrue(decrypts_with(299, 3))


class CoverAndWaveform(unittest.TestCase):
    def test_records_and_cover_ref(self):
        inp = example_input()
        cover = b"\xff\xd8" + bytes(range(256)) * 40 + b"\xff\xd9"
        inp.files["cover.jpg"] = cover
        inp.files["peaks.bin"] = bytes([10, 200])
        inp.doc["cover"] = "cover.jpg"
        # interval 30 is 3 s: 5995 ms needs ceil(5995 / 3000) = 2 bytes.
        inp.doc["footer"]["waveform"] = {"interval": 30, "peaks": "peaks.bin"}
        p = Parsed(inp.build())
        self.assertEqual([r[0] for r in p.records], [1, 2, 3, 4, 5, 6, 0])
        self.assertEqual(p.record(3), struct.pack("<HI", 30, 2) + bytes([10, 200]))
        self.assertEqual(p.record(4), cover)
        # cover_ref: len as a shortest-form integer, hash as 8 bytes in
        # xxHash's canonical big-endian order (A.1). "len" sorts before
        # "hash" because it is the shorter key.
        expected = (b"\x69cover_ref\xa2\x63len" + b"\x19" + struct.pack(">H", len(cover))
                    + b"\x64hash\x48" + xxh(cover).to_bytes(8, "big"))
        self.assertIn(expected, p.body(b"META"))

    def test_extra_key_is_sorted_into_place(self):
        inp = example_input()
        inp.doc["meta"]["extra"] = [{"key": "zz", "value_cbor": "01"},
                                    {"key": "x-long-key-name", "value_cbor": "8201f6"}]
        meta = Parsed(inp.build()).body(b"META")
        self.assertEqual(meta[0], 0xa7)
        # "zz" is the shortest key, so it sorts first.
        self.assertEqual(meta[1:5], b"\x62zz\x01")
        self.assertTrue(meta.endswith(b"\x6fx-long-key-name\x82\x01\xf6"))


class Rejections(unittest.TestCase):
    def rejected(self, mutate, files=None):
        inp = example_input()
        mutate(inp.doc)
        inp.files.update(files or {})
        with self.assertRaises(Rejected) as cm:
            inp.build()
        return cm.exception.cls

    # Class 1: the input breaks packaging-input.md.

    def test_unknown_key(self):
        self.assertEqual(self.rejected(lambda d: d["header"].update(chanels=1)), SCHEMA)

    def test_election_for_an_absent_section(self):
        def m(d):
            d["protection"]["elect_chunk_encryption"]["sync"] = True
        self.assertEqual(self.rejected(m), SCHEMA)

    def test_chunks_length(self):
        self.assertEqual(self.rejected(lambda d: d["transcript"]["chunks"].append(None)), SCHEMA)

    def test_wrong_key_count(self):
        def m(d):
            d["protection"]["protect"] = {"scheme": "full", "nonce": "00" * 8, "keys": []}
        self.assertEqual(self.rejected(m), SCHEMA)

    def test_subsample_len_given_for_full(self):
        def m(d):
            d["protection"]["protect"] = {
                "scheme": "full", "subsample_enc_len": 16, "nonce": "00" * 8,
                "keys": [{"key_id": "00" * 16, "key": "00" * 16}]}
        self.assertEqual(self.rejected(m), SCHEMA)

    def test_extra_key_defined_by_a5(self):
        def m(d):
            d["meta"]["extra"] = [{"key": "cover_ref", "value_cbor": "01"}]
        self.assertEqual(self.rejected(m), SCHEMA)

    def test_number_written_as_string(self):
        self.assertEqual(self.rejected(lambda d: d["header"].update(duration_ms="5995")), SCHEMA)

    def test_boolean_is_not_an_integer(self):
        self.assertEqual(self.rejected(lambda d: d["header"].update(channels=True)), SCHEMA)

    def test_uppercase_hex(self):
        def m(d):
            d["meta"]["extra"] = [{"key": "k", "value_cbor": "F6"}]
        self.assertEqual(self.rejected(m), SCHEMA)

    def test_missing_file(self):
        self.assertEqual(self.rejected(lambda d: d["audio"].update(packets="nope")), SCHEMA)

    # Class 2: the value does not fit its field.

    def test_title_over_65535_bytes(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][1].update(title="t" * 65536)),
                         UNREPRESENTABLE)

    def test_depth_over_255(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][1].update(depth=256)),
                         UNREPRESENTABLE)

    # Class 3: the file would fail an A.15 rule the writer evaluates.

    def test_plen_zero(self):
        self.assertEqual(self.rejected(lambda d: None, {"audio.pkts": b"\x00\x00"}), RULE)

    def test_packets_do_not_tile(self):
        bad = example_input().files["audio.pkts"] + b"\x05"
        self.assertEqual(self.rejected(lambda d: None, {"audio.pkts": bad}), RULE)

    def test_duration_outside_the_record_count(self):
        self.assertEqual(self.rejected(lambda d: d["header"].update(duration_ms=6001)), RULE)

    def test_chapter_at_duration(self):
        def m(d):
            d["chapters"][1]["start_ms"] = 5995
        self.assertEqual(self.rejected(m), RULE)

    def test_chapter_zero_not_at_zero(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][0].update(start_ms=5)), RULE)

    def test_chapters_out_of_order(self):
        def m(d):
            d["chapters"].append({"start_ms": 100, "depth": 0, "title": "late"})
            d["transcript"]["chunks"].append(None)
        self.assertEqual(self.rejected(m), RULE)

    def test_depth_with_no_parent(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][1].update(depth=2)), RULE)

    def test_same_start_at_the_same_depth(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][1].update(start_ms=0)), RULE)

    def test_total_samples_below_pre_skip(self):
        def m(d):
            d["header"].update(duration_ms=20, pre_skip=1920)
            d["chapters"] = d["chapters"][:1]
            d["transcript"]["chunks"] = d["transcript"]["chunks"][:1]
            d["footer"] = {"total_samples": 960}
        self.assertEqual(self.rejected(m, {"audio.pkts": b"\x01\x00\xaa"}), RULE)

    def test_overlapping_pauses(self):
        def m(d):
            d["footer"]["pause_map"]["entries"] = [[100, 400], [300, 400]]
        self.assertEqual(self.rejected(m), RULE)

    def test_pause_shorter_than_the_declared_minimum(self):
        def m(d):
            d["footer"]["pause_map"]["entries"] = [[100, 149]]
        self.assertEqual(self.rejected(m), RULE)

    def test_waveform_count(self):
        def m(d):
            d["footer"]["waveform"] = {"interval": 30, "peaks": "peaks.bin"}
        self.assertEqual(self.rejected(m, {"peaks.bin": bytes(3)}), RULE)

    def test_reserved_locator_scheme(self):
        def m(d):
            d["sync"] = [{"edition_id": "e", "locator_scheme": 2, "anchor_granularity": 1,
                          "content_hash": "00" * 32, "chunks": [None, None]}]
        self.assertEqual(self.rejected(m), RULE)

    def test_tagged_extra_value(self):
        def m(d):
            d["meta"]["extra"] = [{"key": "k", "value_cbor": "c100"}]   # tag 1 on integer 0
        self.assertEqual(self.rejected(m), RULE)

    def test_oversized_thumbnail(self):
        self.assertEqual(self.rejected(lambda d: None, {"thumb.jpg": bytes(32769)}), RULE)

    def test_oversized_meta(self):
        self.assertEqual(self.rejected(lambda d: d["meta"].update(description="d" * 262144)),
                         RULE)

    def test_byte_order_mark_in_a_title(self):
        self.assertEqual(self.rejected(lambda d: d["chapters"][1].update(title="\ufeffTwo")),
                         RULE)

    def test_core_over_two_mebibytes(self):
        # At a 20 ms quantum, 175 000 packets need 175 001 seek entries,
        # which is 2.1 MB of SEEK before AUDI.
        def m(d):
            d["header"].update(duration_ms=3500000, quantum_ms=20)
            d["chapters"] = d["chapters"][:1]
            d["transcript"]["chunks"] = d["transcript"]["chunks"][:1]
            d["footer"] = {}
        self.assertEqual(self.rejected(m, {"audio.pkts": b"\x01\x00\xaa" * 175000}), RULE)

    def chunk_rejected(self, data, raw_len):
        def m(d):
            d["transcript"]["chunks"][0]["raw_len"] = raw_len
        return self.rejected(m, {"trsc-0.zst": data})

    def test_chunk_of_two_frames(self):
        one = chunks.compress(b"a" * 50)
        self.assertEqual(self.chunk_rejected(one + one, 50), RULE)

    def test_chunk_with_no_content_size(self):
        frame = zstandard.ZstdCompressor(write_content_size=False).compress(b"a" * 50)
        self.assertEqual(self.chunk_rejected(frame, 50), RULE)

    def test_chunk_raw_len_disagrees(self):
        self.assertEqual(self.chunk_rejected(chunks.compress(b"a" * 50), 51), RULE)

    def test_chunk_with_a_16_mib_window(self):
        params = zstandard.ZstdCompressionParameters.from_level(3, window_log=24)
        raw = bytes(17 << 20)
        frame = zstandard.ZstdCompressor(compression_params=params).compress(raw)
        self.assertEqual(zframe.inspect(frame).window_size, 1 << 24)
        self.assertEqual(self.chunk_rejected(frame, len(raw)), RULE)

    def test_chunk_that_is_not_a_frame(self):
        self.assertEqual(self.chunk_rejected(b"not zstd at all", 15), RULE)


class TrustedContents(unittest.TestCase):
    """A writer accepts an input whose only fault is inside a packet or a
    chunk (packaging-input.md)."""

    def test_sixty_ms_packet_is_accepted(self):
        inp = example_input()
        # TOC 0x18: SILK narrowband, 60 ms, mono, one frame. It fails
        # AUDI-FRAME-DURATION, which a writer does not evaluate.
        payloads = plain_payloads(300)
        payloads[10] = b"\x18" + payloads[10][1:]
        inp.files["audio.pkts"] = records(payloads)
        self.assertEqual(Parsed(inp.build()).body(b"AUDI"), inp.files["audio.pkts"])

    def test_chunk_with_bad_contents_is_accepted(self):
        inp = example_input()
        # A padded varint, 80 00, in a perfectly good frame.
        inp.files["trsc-0.zst"] = chunks.compress(b"\x80\x00" + bytes(410))
        self.assertEqual(Parsed(inp.build()).body(b"CDAT"), inp.files["trsc-0.zst"])


class Primitives(unittest.TestCase):
    def test_varint_boundaries(self):
        for value, encoded in ((0, "00"), (127, "7f"), (128, "8001"), (16383, "ff7f"),
                               (16384, "808001"), (0xFFFFFFFF, "ffffffff0f")):
            self.assertEqual(varint.encode(value), bytes.fromhex(encoded))
            self.assertEqual(varint.decode(bytes.fromhex(encoded)), (value, len(encoded) // 2))

    def test_varint_rejections(self):
        for bad in ("808080808000", "ffffffff1f", "8000", "80"):
            with self.assertRaises(varint.VarintError):
                varint.decode(bytes.fromhex(bad))

    def test_cbor_heads_are_shortest_form(self):
        self.assertEqual(cbor.uint(23), b"\x17")
        self.assertEqual(cbor.uint(24), b"\x18\x18")
        self.assertEqual(cbor.uint(256), b"\x19\x01\x00")
        self.assertEqual(cbor.uint(65536), b"\x1a\x00\x01\x00\x00")
        self.assertEqual(cbor.uint(1 << 32), b"\x1b\x00\x00\x00\x01\x00\x00\x00\x00")

    def test_cbor_floats_are_always_binary64(self):
        # 1.0 fits a half float. D1 says binary64 regardless.
        self.assertEqual(cbor.float64(1.0), bytes.fromhex("fb3ff0000000000000"))
        self.assertEqual(cbor.float64(1), bytes.fromhex("fb3ff0000000000000"))

    def test_cbor_map_sorts_by_encoded_key(self):
        got = cbor.map_([(cbor.tstr("bb"), b"\x01"), (cbor.tstr("a"), b"\x02"),
                         (cbor.tstr("ab"), b"\x03")])
        self.assertEqual(got, b"\xa3\x61a\x02\x62ab\x03\x62bb\x01")

    def test_cbor_item_check(self):
        for ok in ("00", "f6", "8201f6", "9f0102ff", "bf6161f6ff", "5f4161ff",
                   "fb3ff0000000000000", "a16161820102"):
            cbor.check_untagged_item(bytes.fromhex(ok))
        for bad in ("", "0000", "82", "9f01", "ff", "bf6161ff", "5f6161ff", "1c", "f800"):
            with self.assertRaises(cbor.NotWellFormed):
                cbor.check_untagged_item(bytes.fromhex(bad))
        for tagged in ("c100", "81c100", "a16161c100"):
            with self.assertRaises(cbor.Tagged):
                cbor.check_untagged_item(bytes.fromhex(tagged))

    def test_zframe_reads_what_zstd_wrote(self):
        raw = b"abc" * 1000
        frame = chunks.compress(raw)
        info = zframe.inspect(frame)
        self.assertEqual((info.content_size, info.frame_len, info.has_dict_id),
                         (len(raw), len(frame), False))
        self.assertLessEqual(info.window_size, 8388608)
        # With a checksum the frame is 4 bytes longer, and still one frame.
        with_sum = zstandard.ZstdCompressor(write_checksum=True).compress(raw)
        self.assertEqual(zframe.inspect(with_sum).frame_len, len(with_sum))
        # The first frame's extent stops where a second one begins.
        self.assertEqual(zframe.inspect(frame + frame).frame_len, len(frame))

    def test_fixture_chunks_meet_the_frame_rules(self):
        raw = chunks.span_stream([(0, 900, "Hello there.", [(0, 0, 5), (400, 6, 6)])],
                                 word_level=True)
        info = zframe.inspect(chunks.compress(raw))
        self.assertEqual(info.content_size, len(raw))
        self.assertEqual(zstandard.ZstdDecompressor().decompress(chunks.compress(raw)), raw)
        anchors = chunks.anchor_stream([(0, chunks.AUDIO_ONLY, b""), (1200, 0, b"/4/2")])
        self.assertEqual(anchors, b"\x00\x01\x00" + b"\xb0\x09\x00\x04/4/2")


if __name__ == "__main__":
    unittest.main()
