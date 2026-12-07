# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Transcript, sync and chunk data.

The fixture is book.py: four chapters, a word-level transcript and two
sync editions, built from checked-in packets and checked-in compressed
chunks. What the C reader hands back is compared with what book.py says
went in, and never with the reader's own output.

Invalid files are built below the writer (lfacgen.raw), since a writer
refuses to produce them.
"""

import copy
import json
import os
import struct
import subprocess
import tempfile
import unittest

import zstandard

import book
from lfacgen import Rejected, build, chunks, rules, varint, zframe
from lfacgen.raw import Raw
from test_lfacgen import Input, Parsed, protected_doc
from test_reader import ENV, TOOLS, Files
from test_writer import materialize, pack

NOW = rules.ALL
needs_tools = unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
ENC = os.path.join(TOOLS, "lfacenc") if TOOLS else None


def tool(name, *args):
    return subprocess.run([os.path.join(TOOLS, name), *args], capture_output=True, env=ENV,
                          timeout=300)


def text_of(s):
    """What lfacinfo prints for bytes: \\u00XX for each byte that is not
    printable ASCII. json.loads turns those into code points 0-255."""
    return s.encode("latin-1")


class Scratch:
    def __init__(self):
        self.files = Files()

    def info(self, data, *flags):
        p = tool("lfacinfo", "--json", *flags, self.files.path(data))
        assert p.returncode == 0, p.stderr.decode() + p.stdout.decode()
        return json.loads(p.stdout)

    def conform(self, data, *flags):
        p = tool("lfacconform", "--json", *flags, self.files.path(data))
        assert p.returncode in (0, 1, 4), p.stderr.decode()
        return json.loads(p.stdout)


def book_input():
    return Input(*book.doc_and_files())


# ---- editing chunks below the writer ----------------------------------------

class ChunkEdit:
    """Take a file's chunks out, let a test change them, and put them back.

    Each entry of .chunks is [section tag, descriptor position in that
    section's body, compressed bytes, raw_len], in the order the chunks sit
    in CDAT. put() lays them out again under A.12's tiling and rewrites the
    descriptors, unless told to break one of those on purpose.
    """

    def __init__(self, data):
        self.raw = Raw(data)
        self.body_off = self.raw.cdat_body_was
        cdat = self.raw.section(b"CDAT").body
        self.chunks = []
        for tag, pos in self._descriptors():
            body = self.raw.section(tag).body
            off, comp_len, raw_len = struct.unpack_from("<QII", body, pos)
            if off or comp_len or raw_len:
                at = off - self.body_off
                self.chunks.append([tag, pos, cdat[at:at + comp_len], raw_len, off])
        self.chunks.sort(key=lambda c: c[4])
        for c in self.chunks:
            c.pop()

    def _descriptors(self):
        out = []
        for s in self.raw.sections:
            if s.tag == b"TRSC":
                out += [(b"TRSC", 8 + 16 * k) for k in range((len(s.body) - 8) // 16)]
            elif s.tag == b"SYNC":
                o = 8
                for _ in range(struct.unpack_from("<H", s.body, 0)[0]):
                    o += 36 + struct.unpack_from("<H", s.body, o + 2)[0]
                    count = struct.unpack_from("<I", s.body, o)[0]
                    out += [(b"SYNC", o + 4 + 16 * k) for k in range(count)]
                    o += 4 + 16 * count
        return out

    def find(self, tag, index=0):
        return [c for c in self.chunks if c[0] == tag][index]

    def put(self, pad=b"\0", gap=0, tail=b"", comp_len_delta=0):
        cdat = bytearray()
        for i, (tag, pos, data, raw_len) in enumerate(self.chunks):
            cdat += pad * (-len(cdat) % 8)
            if i > 0:
                cdat += bytes(gap)
            sec = self.raw.section(tag)
            body = bytearray(sec.body)
            struct.pack_into("<QII", body, pos, self.body_off + len(cdat),
                             len(data) + comp_len_delta, raw_len)
            sec.body = bytes(body)
            cdat += data
        self.raw.section(b"CDAT").body = bytes(cdat) + tail
        return self.raw.assemble()


def spans_stream(*spans, word_level=True):
    return chunks.span_stream(list(spans), word_level=word_level)


@needs_tools
class RoundTrip(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.s = Scratch()
        cls.inp = book_input()
        cls.data = cls.inp.build()
        cls.text = cls.s.info(cls.data, "--text")["text"]

    def test_the_fixture_chunks_hold_what_book_says(self):
        raw = book.raw_chunks()
        for name, data in book.all_chunk_files().items():
            with self.subTest(name):
                self.assertEqual(zstandard.ZstdDecompressor().decompress(data),
                                 raw[name[:-4]])

    def test_both_writers_give_the_same_file(self):
        with tempfile.TemporaryDirectory() as d:
            materialize(self.inp, d)
            out = os.path.join(d, "o.lfac")
            p = pack(d, out)
            self.assertEqual(p.returncode, 0, p.stderr.decode())
            with open(out, "rb") as f:
                self.assertEqual(f.read(), bytes(self.data))

    def test_the_file_conforms(self):
        out = self.s.conform(self.data)
        self.assertEqual(out["verdict"], "conforming", out["fail"])
        self.assertEqual(set(out["pass"]), NOW)

    def test_span_streams_round_trip_exactly(self):
        t = self.text["transcript"]
        self.assertEqual(t["granularity"], 2)
        self.assertEqual(len(t["chapters"]), len(book.CHAPTERS))
        for k, chapter in enumerate(t["chapters"]):
            with self.subTest(chapter=k):
                self.assertEqual(chapter["status"], "ok")
                want = book.SPANS.get(k)
                # A chapter with no chunk: the parent whose span is empty
                # (A.7), and the chapter that simply has no transcript.
                self.assertEqual(chapter["present"], want is not None)
                got = [(sp["start_delta_ms"], sp["dur_ms"], text_of(sp["text"]).decode("utf-8"),
                        [tuple(w) for w in sp["words"]]) for sp in chapter["spans"]]
                self.assertEqual(got, want or [])
                # start_ms is the deltas summed, from the chapter's start.
                at = 0
                for sp in chapter["spans"]:
                    at += sp["start_delta_ms"]
                    self.assertEqual(sp["start_ms"], at)

    def test_words_address_the_right_bytes(self):
        sp = self.text["transcript"]["chapters"][2]["spans"][0]
        text = text_of(sp["text"])
        words = [text[off:off + n].decode("utf-8") for _, off, n in sp["words"]]
        self.assertEqual(words, text.decode("utf-8").split(" "))

    def test_anchors_come_back_exactly_as_written(self):
        # Text-to-audio is not implemented. What a
        # client needs for it is every anchor, flag and locator, unchanged.
        self.assertEqual(len(self.text["editions"]), 2)
        for e, edition in enumerate(self.text["editions"]):
            want_ed = book.EDITIONS[e]
            self.assertEqual(text_of(edition["edition_id"]).decode(), want_ed["edition_id"])
            self.assertEqual(edition["locator_scheme"], want_ed["locator_scheme"])
            self.assertEqual(edition["anchor_granularity"], want_ed["anchor_granularity"])
            self.assertEqual(edition["content_hash"], want_ed["content_hash"])
            for k, chapter in enumerate(edition["chapters"]):
                with self.subTest(edition=e, chapter=k):
                    want = want_ed["anchors"].get(k)
                    self.assertEqual(chapter["status"], "ok")
                    self.assertEqual(chapter["present"], want is not None)
                    got = [(a["audio_delta_ms"], a["aflags"], text_of(a["locator"]))
                           for a in chapter["anchors"]]
                    self.assertEqual(got, want or [])

    def test_a_reader_marks_the_scheme_it_does_not_know(self):
        self.assertEqual([e["known_scheme"] for e in self.text["editions"]], [True, False])

    def test_sync_descriptors_are_packed(self):
        f = Parsed(self.data)
        body = f.body(b"SYNC")
        ids = [ed["edition_id"].encode() for ed in book.EDITIONS]
        n = len(book.CHAPTERS)
        # 8, then per edition 40 + edition_id_len + 16 x chapter_count,
        # with nothing in between (A.9).
        self.assertEqual(len(body), 8 + sum(40 + len(i) + 16 * n for i in ids))
        o = 8
        for i in ids:
            self.assertEqual(body[o + 36:o + 36 + len(i)], i)
            self.assertEqual(struct.unpack_from("<I", body, o + 36 + len(i))[0], n)
            o += 40 + len(i) + 16 * n
        # The second edition's chapter_count is not on a 4-byte boundary,
        # so reading it took an unaligned load.
        self.assertNotEqual((8 + 40 + len(ids[0]) + 16 * n + 36 + len(ids[1])) % 4, 0)

    def test_an_empty_stream_is_a_chunk_too(self):
        # Zero spans is not the same as no chunk: the descriptor is real.
        inp = book_input()
        inp.files["trsc-1.zst"] = chunks.compress(b"")
        inp.doc["transcript"]["chunks"][1]["raw_len"] = 0
        ch = self.s.info(inp.build(), "--text")["text"]["transcript"]["chapters"][1]
        self.assertEqual((ch["status"], ch["present"], ch["spans"]), ("ok", True, []))


@needs_tools
class Translation(unittest.TestCase):
    """Audio to text (A.9), on edition 0. Chapter 1 starts at 0 and its
    anchors sit at 0 (audio only), 1500, 1500 (text only), 2600,
    3200 (audio only) and 3600. Chapter 3 starts at 9000 and opens with an
    audio-only anchor, then has one at 11 000."""

    @classmethod
    def setUpClass(cls):
        cls.s = Scratch()
        cls.data = book_input().build()

    def at(self, t, edition=0):
        out = self.s.info(self.data, "--text-at", str(edition), str(t))["text_at"][0]
        self.assertEqual(out["status"], "ok")
        return out

    def locator(self, t):
        pos = self.at(t)["position"]
        return None if pos is None else text_of(pos["locator"])

    def test_the_governing_anchor(self):
        self.assertEqual(self.locator(2000), b"/4/2[c1]/2")
        self.assertEqual(self.locator(2600), b"/4/2[c1]/4")
        self.assertEqual(self.locator(3999), b"/4/2[c1]/6")
        self.assertEqual(self.locator(4000), b"/4/4/2")       # the next chapter's chunk

    def test_text_only_anchors_are_skipped(self):
        # At 1500 there are two anchors. The later one is TEXT_ONLY and
        # has no audio counterpart, so the one before it governs.
        pos = self.at(1500)["position"]
        self.assertEqual((pos["anchor"], text_of(pos["locator"])), (1, b"/4/2[c1]/2"))

    def test_audio_only_clamps_to_the_nearest_earlier_text_position(self):
        # 3300 is inside the aside that starts at 3200.
        pos = self.at(3300)["position"]
        self.assertEqual((pos["anchor"], pos["audio_ms"], text_of(pos["locator"])),
                         (3, 2600, b"/4/2[c1]/4"))

    def test_no_position_when_a_chapter_opens_with_audio_only(self):
        self.assertIsNone(self.at(500)["position"])

    def test_the_previous_chapters_chunk_is_not_searched(self):
        # Chapter 3 opens with an introduction. Chapter 2 has perfectly
        # good anchors just before it, and they must not be used.
        out = self.at(9500)
        self.assertEqual(out["chapter"], 3)
        self.assertIsNone(out["position"])
        self.assertEqual(self.locator(11000), b"/4/6/2")

    def test_no_position_in_a_chapter_with_no_chunk(self):
        self.assertIsNone(self.at(9500, edition=1)["position"])

    def test_only_the_chapters_chunk_is_read(self):
        f = Parsed(self.data)
        p = tool("lfacinfo", "--trace-reads", "--text-at", "0", "9500",
                 self.s.files.path(self.data))
        self.assertEqual(p.returncode, 0)
        cdat = f.section(b"CDAT")
        reads = []
        for line in p.stderr.decode().splitlines():
            parts = line.split()
            nums = [int(x) for x in parts if x.isdigit()]
            if len(nums) >= 2 and cdat[3] <= nums[0] < cdat[3] + cdat[4]:
                reads.append((nums[0], nums[1]))
        self.assertEqual(len(reads), 1, p.stderr.decode())
        # It is the chunk of edition 0, chapter 3.
        self.assertEqual(reads[0][1], len(book.chunk_files()["sync-0-3.zst"]))


@needs_tools
class CdatLayout(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = bytes(book_input().build())
        cls.edit = ChunkEdit(cls.data)
        cls.f = Parsed(cls.data)

    def descriptors(self):
        out = []
        for tag, pos in self.edit._descriptors():
            off, comp_len, raw_len = struct.unpack_from("<QII", self.f.body(tag), pos)
            if off or comp_len or raw_len:
                out.append((off, comp_len, raw_len, tag))
        return sorted(out)

    def test_chunks_tile_cdat(self):
        _, _, _, body_off, body_len, _ = self.f.section(b"CDAT")
        cursor = body_off
        for off, comp_len, _, _ in self.descriptors():
            self.assertEqual(off % 8, 0)                       # starts on an 8-byte boundary
            self.assertGreaterEqual(off, cursor)               # no overlap
            self.assertEqual(off, cursor + (-cursor % 8))      # no gap beyond the padding
            self.assertEqual(self.data[cursor:off], bytes(off - cursor))   # padding is zero
            self.assertLessEqual(off + comp_len, body_off + body_len)      # inside the body
            cursor = off + comp_len
        self.assertEqual(cursor, body_off + body_len)          # the body ends with the last chunk

    def test_comp_len_excludes_the_padding(self):
        files = book.chunk_files()
        got = sorted(self.data[off:off + n] for off, n, _, _ in self.descriptors())
        self.assertEqual(got, sorted(files.values()))
        # Some chunk here is not a multiple of 8 long, so there is padding
        # for comp_len to exclude.
        self.assertTrue(any(len(v) % 8 for v in files.values()))

    def test_chunk_order_is_a12s(self):
        # By chapter, and within a chapter the transcript chunk first,
        # then sync chunks in edition order.
        want = ["trsc-1", "sync-0-1", "sync-1-1", "trsc-2", "sync-0-2", "sync-0-3"]
        files = book.chunk_files()
        got = [self.data[off:off + n] for off, n, _, _ in self.descriptors()]
        self.assertEqual(got, [files[n + ".zst"] for n in want])

    def test_every_chunk_meets_the_frame_rules(self):
        for off, comp_len, raw_len, _ in self.descriptors():
            info = zframe.inspect(self.data[off:off + comp_len])
            self.assertEqual(info.frame_len, comp_len)         # exactly one frame
            self.assertFalse(info.has_dict_id)
            self.assertEqual(info.content_size, raw_len)
            self.assertLessEqual(info.window_size, 8 * 1024 * 1024)
            self.assertLessEqual(raw_len, 268435456)

    def test_cdat_is_absent_without_transcript_or_sync(self):
        inp = book_input()
        del inp.doc["transcript"]
        inp.doc["sync"] = []
        f = Parsed(inp.build())
        self.assertNotIn(b"CDAT", [s[0] for s in f.sections])
        self.assertEqual(f.flags & 0x000A, 0)

    def test_all_zero_directories_give_an_empty_cdat(self):
        inp = book_input()
        inp.doc["transcript"]["chunks"] = [None] * 4
        inp.doc["sync"] = []
        data = inp.build()
        self.assertEqual(Parsed(data).section(b"CDAT")[4], 0)
        self.assertEqual(Scratch().conform(data)["verdict"], "conforming")

    def test_a_chunk_over_one_mebibyte_round_trips(self):
        # The reader decompresses in a stream, and nothing about a chunk
        # is limited to one read.
        import random
        rng = random.Random(5)
        text = bytes(rng.randrange(0x20, 0x7F) for _ in range(1500000)).decode()
        raw = chunks.span_stream([(20, 1000, text, [])], word_level=True)
        inp = book_input()
        inp.files["trsc-1.zst"] = chunks.compress(raw)
        inp.doc["transcript"]["chunks"][1]["raw_len"] = len(raw)
        self.assertGreater(len(inp.files["trsc-1.zst"]), 1 << 20)
        s = Scratch()
        data = inp.build()
        ch = s.info(data, "--text")["text"]["transcript"]["chapters"][1]
        self.assertEqual(ch["status"], "ok")
        self.assertEqual(text_of(ch["spans"][0]["text"]).decode(), text)
        self.assertEqual(s.conform(data)["verdict"], "conforming")


# ---- invalid files ------------------------------------------------------------

def _frame(raw, **kw):
    params = dict(write_content_size=True, write_checksum=False, write_dict_id=False)
    params.update(kw)
    return zstandard.ZstdCompressor(level=3, **params).compress(raw)


def _replace(tag, new_bytes, raw_len=None, index=0):
    def m(e):
        c = e.find(tag, index)
        c[2] = new_bytes
        if raw_len is not None:
            c[3] = raw_len
        return e.put()
    return m


def _spans(raw):
    """A TRSC chunk holding these raw bytes."""
    return _replace(b"TRSC", chunks.compress(raw), len(raw))


def _anchors(raw):
    return _replace(b"SYNC", chunks.compress(raw), len(raw))


def _trsc_head(**fields):
    def m(e):
        s = e.raw.section(b"TRSC")
        count, gran, r1, r2, r3 = struct.unpack_from("<IBBBB", s.body, 0)
        v = dict(count=count, granularity=gran, reserved=0, extra=b"")
        v.update(fields)
        s.body = (struct.pack("<IB", v["count"], v["granularity"]) +
                  v["reserved"].to_bytes(3, "little") + s.body[8:] + v["extra"])
        return e.put()
    return m


def _swap_two_chunks(e):
    e.chunks[0], e.chunks[1] = e.chunks[1], e.chunks[0]
    return e.put()


def _overlap(e):
    data = e.put()
    r = Raw(data)
    first, second = e.chunks[0], e.chunks[1]
    body = bytearray(r.section(second[0]).body)
    off = struct.unpack_from("<Q", r.section(first[0]).body, first[1])[0]
    struct.pack_into("<Q", body, second[1], off)
    r.section(second[0]).body = bytes(body)
    return r.assemble()


def _past_the_end(e):
    last = e.chunks[-1]
    data = e.put()
    r = Raw(data)
    body = bytearray(r.section(last[0]).body)
    comp_len = struct.unpack_from("<I", body, last[1] + 8)[0]
    struct.pack_into("<I", body, last[1] + 8, comp_len + 64)
    r.section(last[0]).body = bytes(body)
    return r.assemble()


def _unaligned(e):
    # Every chunk after the first moves 4 bytes on, so none of them starts
    # on the 8-byte grid.
    e.chunks[0][2] = e.chunks[0][2]
    return e.put(gap=4)


def _huge_comp_len(e):
    # A descriptor claiming more than 256 MiB. It also runs past CDAT, so
    # the bounds rule fails with it.
    data = e.put()
    r = Raw(data)
    c = e.chunks[-1]
    body = bytearray(r.section(c[0]).body)
    struct.pack_into("<I", body, c[1] + 8, 268435457)
    r.section(c[0]).body = bytes(body)
    return r.assemble()


BIG = bytes(9 * 1024 * 1024)      # zeros: compresses to a few hundred bytes

# name, how to break the book's file, the rules that must fail.
INVALID = [
    ("trsc-chapter-count", _trsc_head(count=3), ["TRSC-DIR-VALID"]),
    ("trsc-granularity-3", _trsc_head(granularity=3), ["TRSC-DIR-VALID"]),
    ("trsc-body-too-long", _trsc_head(extra=bytes(16)), ["TRSC-DIR-VALID"]),
    ("trsc-reserved-nonzero", _trsc_head(reserved=0x010000), ["RESERVED-ZERO"]),

    ("chunk-unaligned", _unaligned, ["CDAT-CHUNK-BOUNDS"]),
    ("chunk-padding-nonzero", lambda e: e.put(pad=b"\x01"), ["CDAT-CHUNK-BOUNDS"]),
    ("chunk-gap", lambda e: e.put(gap=8), ["CDAT-CHUNK-BOUNDS"]),
    ("cdat-unaddressed-tail", lambda e: e.put(tail=bytes(8)), ["CDAT-CHUNK-BOUNDS"]),
    ("chunks-overlap", _overlap, ["CDAT-CHUNK-BOUNDS"]),
    ("chunk-runs-past-cdat", _past_the_end, ["CDAT-CHUNK-BOUNDS"]),
    ("comp-len-over-256-mib", _huge_comp_len, ["CDAT-CHUNK-LEN", "CDAT-CHUNK-BOUNDS"]),
    ("chunks-out-of-order", _swap_two_chunks, ["CDAT-CHUNK-ORDER"]),

    ("two-frames", _replace(b"TRSC", _frame(b"ab") + _frame(b"cd"), 2), ["CHUNK-ZSTD-FRAME"]),
    # These two do not begin with the zstd magic, which is also how
    # CHUNK-ENC-CONJUNCTION tells cleartext from ciphertext.
    ("skippable-frame", _replace(b"TRSC", struct.pack("<II", 0x184D2A50, 4) + b"skip", 4),
     ["CHUNK-ZSTD-FRAME", "CHUNK-ENC-CONJUNCTION"]),
    ("not-zstd", _replace(b"SYNC", b"plain bytes, no frame here", 26),
     ["CHUNK-ZSTD-FRAME", "CHUNK-ENC-CONJUNCTION"]),
    ("no-content-size", _replace(b"TRSC", _frame(b"abcd", write_content_size=False), 4),
     ["CHUNK-ZSTD-FRAME"]),
    ("raw-len-disagrees", _replace(b"TRSC", _frame(b"abcd"), 5), ["CHUNK-ZSTD-FRAME"]),
    # Hand-made: a frame header with a 1-byte dictionary ID of 7, then one
    # raw block holding "abcd".
    ("dictionary-id", _replace(b"TRSC", bytes.fromhex("28b52ffd") + bytes([0x21, 0x07, 0x04]) +
                               bytes([0x21, 0x00, 0x00]) + b"abcd", 4), ["CHUNK-ZSTD-FRAME"]),
    # The frame is made in InvalidFiles.build: it is 9 MiB of input.
    ("window-over-8-mib", None, ["CHUNK-ZSTD-FRAME"]),
    ("truncated-frame", lambda e: _replace(b"TRSC", e.find(b"TRSC")[2][:-3])(e),
     ["CHUNK-ZSTD-FRAME"]),

    ("varint-six-bytes", _spans(b"\x80\x80\x80\x80\x80\x01" + bytes(4)), ["CHUNK-VARINT-BOUND"]),
    ("varint-2-to-the-32", _spans(b"\x80\x80\x80\x80\x10" + bytes(4)), ["CHUNK-VARINT-BOUND"]),
    ("varint-padded", _spans(b"\x80\x00" + bytes(4)), ["CHUNK-VARINT-BOUND"]),
    ("text-len-past-the-end", _spans(varint.encode(0) + varint.encode(5) + varint.encode(200) +
                                     b"short" + varint.encode(0)), ["CHUNK-VARINT-BOUND"]),
    ("word-outside-its-text", _spans(spans_stream((0, 5, "abc", [(0, 2, 2)]))),
     ["CHUNK-VARINT-BOUND"]),
    ("word-count-past-the-end", _spans(varint.encode(0) + varint.encode(5) + varint.encode(1) +
                                       b"a" + varint.encode(100)), ["CHUNK-VARINT-BOUND"]),
    ("stream-ends-inside-a-span", _spans(spans_stream((0, 5, "abc", []))[:-1] + b"\x80"),
     ["CHUNK-VARINT-BOUND"]),
    ("locator-len-past-the-end", _anchors(varint.encode(0) + b"\x00" + varint.encode(40) + b"/4"),
     ["CHUNK-VARINT-BOUND"]),

    ("anchor-both-flags", _anchors(chunks.anchor_stream([(0, 3, b"")])), ["CHUNK-STREAM-VALID"]),
    ("audio-only-with-a-locator", _anchors(chunks.anchor_stream([(0, 1, b"/4")])),
     ["CHUNK-STREAM-VALID"]),
    ("text-only-with-a-delta", _anchors(chunks.anchor_stream([(0, 0, b"/2"), (5, 2, b"/4")])),
     ["CHUNK-STREAM-VALID"]),

    ("anchor-reserved-flag-bit", _anchors(chunks.anchor_stream([(0, 0x10, b"/4")])),
     ["RESERVED-ZERO"]),
    ("span-text-not-utf8", _spans(varint.encode(0) + varint.encode(5) + varint.encode(2) +
                                  b"\xc3\x28" + varint.encode(0)), ["TEXT-UTF8"]),
    ("span-text-with-a-bom", _spans(varint.encode(0) + varint.encode(5) + varint.encode(4) +
                                    b"\xef\xbb\xbfa" + varint.encode(0)), ["TEXT-UTF8"]),
    ("cfi-locator-not-utf8", _anchors(chunks.anchor_stream([(0, 0, b"/4\xff")])), ["TEXT-UTF8"]),
]


def window_25_frame():
    """A frame whose header declares a 32 MiB window."""
    params = zstandard.ZstdCompressionParameters.from_level(
        3, window_log=25, write_content_size=True, write_checksum=False, write_dict_id=False)
    c = zstandard.ZstdCompressor(compression_params=params).compressobj(size=len(BIG))
    return c.compress(BIG) + c.flush()


@needs_tools
class InvalidFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.s = Scratch()
        cls.base = bytes(book_input().build())

    def build(self, name, mutate):
        e = ChunkEdit(self.base)
        if name == "window-over-8-mib":
            frame = window_25_frame()
            self.assertGreater(zframe.inspect(frame).window_size, 8 * 1024 * 1024)
            return _replace(b"TRSC", frame, len(BIG))(e)
        return mutate(e)

    def test_each_breaks_exactly_its_rule(self):
        covered = set()
        for name, mutate, must_fail in INVALID:
            with self.subTest(name):
                out = self.s.conform(self.build(name, mutate))
                self.assertEqual({f["rule"] for f in out["fail"]}, set(must_fail), out["fail"])
                self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                                 rules.not_evaluated(must_fail, NOW, has_sync=True),
                                 out["not_evaluated"])
                self.assertEqual(out["verdict"], "non-conforming")
                covered.update(must_fail)
        self.assertTrue(set(rules.GROUPS["text"]) <= covered)

    def test_a_private_schemes_locators_are_not_text(self):
        # Edition 1's locators are bytes that are not UTF-8, and that is
        # fine: only scheme 0x01's are strings (A.9).
        self.assertEqual(self.s.conform(self.base)["verdict"], "conforming")

    def test_a_reader_accepts_chunks_in_any_order(self):
        data = _swap_two_chunks(ChunkEdit(self.base))
        self.assertEqual(self.s.conform(data, "--as-reader")["verdict"], "conforming")
        text = self.s.info(data, "--text")["text"]
        got = [(sp["start_delta_ms"], sp["dur_ms"]) for sp in
               text["transcript"]["chapters"][1]["spans"]]
        self.assertEqual(got, [(s[0], s[1]) for s in book.SPANS[1]])
        self.assertEqual(len(text["editions"][0]["chapters"][1]["anchors"]),
                         len(book.ANCHORS_0[1]))

    def test_a_bad_chunk_is_skipped_whole_and_the_rest_stay_readable(self):
        # CHUNK-VARINT-BOUND: skipped, never partly consumed. The stream
        # below has one good span and then a padded varint.
        good = spans_stream((0, 5, "kept?", []))
        data = _spans(good + b"\x80\x00")(ChunkEdit(self.base))
        t = self.s.info(data, "--text")["text"]
        first = t["transcript"]["chapters"][1]
        self.assertNotEqual(first["status"], "ok")
        self.assertEqual(first["spans"], [])            # not even the span that parsed
        self.assertEqual(t["transcript"]["chapters"][2]["status"], "ok")
        self.assertEqual(len(t["transcript"]["chapters"][2]["spans"]), len(book.SPANS[2]))
        self.assertEqual(t["editions"][0]["chapters"][1]["status"], "ok")

    def test_the_reader_refuses_what_the_frame_rules_forbid(self):
        for name in ("two-frames", "skippable-frame", "no-content-size", "raw-len-disagrees",
                     "dictionary-id", "window-over-8-mib", "truncated-frame"):
            with self.subTest(name):
                mutate = next(m for n, m, _ in INVALID if n == name)
                t = self.s.info(self.build(name, mutate), "--text")["text"]
                ch = t["transcript"]["chapters"][1]
                self.assertIn("zstd frame", ch["status"])
                self.assertEqual(ch["spans"], [])

    def test_a_reader_skips_a_bad_directory_and_keeps_the_other(self):
        data = _trsc_head(granularity=3)(ChunkEdit(self.base))
        t = self.s.info(data, "--text")["text"]
        self.assertTrue(t["trsc_skipped"])
        self.assertIsNone(t["transcript"])
        self.assertEqual(len(t["editions"]), 2)

        r = Raw(self.base)
        r.section(b"SYNC").body = r.section(b"SYNC").body[:-5]     # the walk runs out of body
        t = self.s.info(r.assemble(), "--text")["text"]
        self.assertTrue(t["sync_skipped"])
        self.assertEqual(t["editions"], [])
        self.assertEqual(t["transcript"]["chapters"][1]["status"], "ok")

    def test_a_descriptor_outside_cdat_is_refused_not_followed(self):
        r = Raw(self.base)
        body = bytearray(r.section(b"TRSC").body)
        struct.pack_into("<Q", body, 8 + 16, 64)        # points at META
        r.section(b"TRSC").body = bytes(body)
        t = self.s.info(r.assemble(fix_chunk_offsets=False), "--text")["text"]
        self.assertIn("outside CDAT", t["transcript"]["chapters"][1]["status"])


@needs_tools
class Writers(unittest.TestCase):
    """Both writers refuse the same chunk inputs, in the same class."""

    def both(self, mutate):
        inp = book_input()
        mutate(inp)
        try:
            inp.build()
            py = None
        except Rejected as e:
            py = e.cls
        with tempfile.TemporaryDirectory() as d:
            materialize(inp, d)
            p = pack("--check-only", d)
        c = None
        if p.returncode != 0:
            self.assertEqual(p.returncode, 2, p.stderr.decode())
            c = int(p.stderr.decode().split("class ")[1][0])
        self.assertEqual(py, c, p.stderr.decode())
        return py

    def chunk(self, data, raw_len):
        def m(inp):
            inp.files["trsc-1.zst"] = data
            inp.doc["transcript"]["chunks"][1]["raw_len"] = raw_len
        return m

    def test_frame_rules(self):
        self.assertIsNone(self.both(lambda inp: None))
        self.assertEqual(self.both(self.chunk(_frame(b"ab") + _frame(b"cd"), 2)), 3)
        self.assertEqual(self.both(self.chunk(_frame(b"abcd", write_content_size=False), 4)), 3)
        self.assertEqual(self.both(self.chunk(_frame(b"abcd"), 5)), 3)
        self.assertEqual(self.both(self.chunk(window_25_frame(), len(BIG))), 3)
        self.assertEqual(self.both(self.chunk(b"not a frame", 11)), 3)
        self.assertEqual(self.both(self.chunk(b"", 0)), 3)
        self.assertEqual(self.both(self.chunk(_frame(b"abcd")[:-2], 4)), 3)
        self.assertEqual(self.both(self.chunk(
            bytes.fromhex("28b52ffd") + bytes([0x21, 0x07, 0x04, 0x21, 0x00, 0x00]) + b"abcd",
            4)), 3)

    def test_schema(self):
        def short(inp):
            inp.doc["transcript"]["chunks"].pop()
        def granularity(inp):
            inp.doc["transcript"]["granularity"] = 3
        def scheme(inp):
            inp.doc["sync"][0]["locator_scheme"] = 2
        def anchor_granularity(inp):
            inp.doc["sync"][0]["anchor_granularity"] = 3
        def too_many(inp):
            inp.doc["sync"] = [dict(inp.doc["sync"][0], chunks=[None] * 4)] * 128
        def long_id(inp):
            inp.doc["sync"][0]["edition_id"] = "x" * 65536
        def bad_hash(inp):
            inp.doc["sync"][0]["content_hash"] = "ab" * 31
        def raw_len_too_big(inp):
            inp.doc["transcript"]["chunks"][1]["raw_len"] = 1 << 32
        def unknown_key(inp):
            inp.doc["sync"][0]["colour"] = 1
        def missing_file(inp):
            inp.doc["transcript"]["chunks"][1]["path"] = "nope.zst"
        def elect_without(inp):
            inp.doc["sync"] = []
            inp.doc["protection"]["elect_chunk_encryption"]["sync"] = True
        self.assertEqual(self.both(short), 1)
        self.assertEqual(self.both(granularity), 1)
        self.assertEqual(self.both(scheme), 3)
        self.assertEqual(self.both(anchor_granularity), 1)
        self.assertEqual(self.both(too_many), 3)
        self.assertEqual(self.both(long_id), 2)
        self.assertEqual(self.both(bad_hash), 1)
        self.assertEqual(self.both(raw_len_too_big), 2)
        self.assertEqual(self.both(unknown_key), 1)
        self.assertEqual(self.both(missing_file), 1)
        self.assertEqual(self.both(elect_without), 1)

    def test_127_editions_is_the_most(self):
        def most(inp):
            inp.doc["sync"] = [dict(inp.doc["sync"][0], edition_id="e%d" % i,
                                    chunks=[None] * 4) for i in range(127)]
        self.assertIsNone(self.both(most))

    def test_the_election_is_written_at_packaging_time(self):
        inp = book_input()
        inp.doc["protection"]["elect_chunk_encryption"] = {"trsc": True, "sync": False}
        data = inp.build()
        f = Parsed(data)
        self.assertEqual(f.section(b"TRSC")[2], 0x2)
        self.assertEqual(f.section(b"SYNC")[2], 0x0)
        with tempfile.TemporaryDirectory() as d:
            materialize(inp, d)
            out = os.path.join(d, "o.lfac")
            self.assertEqual(pack(d, out).returncode, 0)
            with open(out, "rb") as fh:
                self.assertEqual(fh.read(), bytes(data))
        # Unprotected, so the chunks are cleartext and every rule runs.
        s = Scratch()
        self.assertEqual(s.conform(data)["verdict"], "conforming")
        self.assertEqual(s.info(data, "--text")["text"]["transcript"]["chapters"][1]["status"],
                         "ok")


@needs_tools
class ProtectedChunks(unittest.TestCase):
    """Without keys, a protected file's elected chunks are left alone and
    reported as such. With keys they are in test_protection."""

    def test_ciphertext_chunks_are_not_evaluated_or_read(self):
        inp = book_input()
        inp.doc["protection"]["elect_chunk_encryption"] = {"trsc": True, "sync": False}
        inp.doc = protected_doc(inp.doc)
        data = inp.build()
        s = Scratch()
        out = s.conform(data)
        self.assertEqual(out["fail"], [])
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated([], NOW, has_sync=True, encrypted_without_keys=True,
                                             ciphertext_chunks=True))
        self.assertEqual(out["verdict"], "incomplete")
        t = s.info(data, "--text")["text"]
        self.assertEqual(t["transcript"]["chapters"][1]["status"], "key not supplied")
        # SYNC did not elect, so its chunks are cleartext (A.8: both
        # conditions) and still readable.
        self.assertEqual(t["editions"][0]["chapters"][1]["status"], "ok")

    def test_without_an_election_a_protected_files_chunks_are_cleartext(self):
        inp = book_input()
        inp.doc = protected_doc(inp.doc)
        s = Scratch()
        out = s.conform(inp.build())
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated([], NOW, has_sync=True, encrypted_without_keys=True))
        self.assertIn("CHUNK-STREAM-VALID", out["pass"])


@unittest.skipUnless(ENC and os.path.exists(ENC), "lfacenc was not built")
class Encoder(unittest.TestCase):
    """lfacenc: aligned text in a manifest, in source time, to chunks."""

    @classmethod
    def setUpClass(cls):
        import signals
        cls.dir = tempfile.TemporaryDirectory()
        cls.wav = os.path.join(cls.dir.name, "a.wav")
        signals.write_wav(cls.wav, 48000, signals.speech(10.0, 48000))
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    # Source time. Chapters at 0 (parent), 0 (child), 4000 and 8000.
    CHAPTERS = [{"start": 0, "title": "Part", "depth": 0},
                {"start": 0, "title": "One", "depth": 1},
                {"start": 4000, "title": "Two", "depth": 1},
                {"start": 8000, "title": "Three", "depth": 0}]
    SPANS = [
        {"start": 0, "dur": 900, "text": "First words.", "words": [
            {"start": 0, "off": 0, "len": 5}, {"start": 400, "off": 6, "len": 6}]},
        {"start": 1000, "dur": 800, "text": "More.", "words": []},
        {"start": 4000, "dur": 700, "text": "Chapter two.", "words": [
            {"start": 4100, "off": 0, "len": 7}]},
        {"start": 5200, "dur": 300, "text": "End.", "words": []},
    ]
    ANCHORS = [
        {"audio": 0, "kind": "audio_only"},
        {"audio": 600, "locator": "/4/2"},
        {"locator": "/4/3", "kind": "text_only"},
        {"audio": 4000, "locator": "/4/4"},
        {"audio": 8000, "kind": "audio_only"},
        {"locator": "/4/5", "kind": "text_only"},
        {"audio": 9000, "locator": "/4/6"},
    ]

    def manifest(self, **over):
        doc = {"manifest_version": 1, "audio": "a.wav", "meta": {"title": "T"},
               "chapters": self.CHAPTERS,
               "transcript": {"granularity": "word", "spans": self.SPANS},
               "sync": [{"edition_id": "urn:isbn:1", "locator_scheme": 1,
                         "anchor_granularity": 1, "content_hash": "ee" * 32,
                         "anchors": self.ANCHORS}]}
        doc.update(over)
        doc = {k: v for k, v in doc.items() if v is not None}
        type(self).n += 1
        path = os.path.join(self.dir.name, "m%d.json" % self.n)
        with open(path, "w") as f:
            json.dump(doc, f)
        return path

    def run_enc(self, *flags, **over):
        out = os.path.join(self.dir.name, "o%d.lfac" % (self.n + 1))
        p = tool("lfacenc", "--manifest", self.manifest(**over), "-o", out,
                 "--report=" + os.path.join(self.dir.name, "rep.json"), *flags)
        return p, out

    def test_times_are_shifted_and_cut_by_chapter(self):
        p, out = self.run_enc()
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        self.assertEqual(json.loads(tool("lfacconform", "--json", out).stdout)["verdict"],
                         "conforming")
        info = json.loads(tool("lfacinfo", "--json", "--text", "--chapters", out).stdout)
        starts = [c["start_ms"] for c in info["chapters"]["records"]]
        self.assertEqual(starts, [0, 0, 4020, 8020])
        chapters = info["text"]["transcript"]["chapters"]
        self.assertEqual([c["present"] for c in chapters], [False, True, True, False])
        # Chapter 1 starts at media 0. Its first span is at source 0, which
        # is media 20: a span moves even where the chapter does not.
        got = [(sp["start_delta_ms"], sp["start_ms"], sp["dur_ms"], sp["text"], sp["words"])
               for sp in chapters[1]["spans"]]
        self.assertEqual(got, [(20, 20, 900, "First words.", [[0, 0, 5], [400, 6, 6]]),
                               (1000, 1020, 800, "More.", [])])
        # Chapter 2 starts at media 4020 and its first span at source
        # 4000, media 4020: a delta of 0.
        got = [(sp["start_delta_ms"], sp["text"], sp["words"]) for sp in chapters[2]["spans"]]
        self.assertEqual(got, [(0, "Chapter two.", [[100, 0, 7]]), (1200, "End.", [])])

        ed = info["text"]["editions"][0]
        self.assertEqual(ed["edition_id"], "urn:isbn:1")
        self.assertEqual(ed["content_hash"], "ee" * 32)     # copied, never computed
        anchors = [[(a["audio_delta_ms"], a["aflags"], a["locator"]) for a in c["anchors"]]
                   for c in ed["chapters"]]
        self.assertEqual(anchors, [
            [],
            [(20, 1, ""), (600, 0, "/4/2"), (0, 2, "/4/3")],
            [(0, 0, "/4/4")],
            # A TEXT_ONLY anchor takes the time of the one before it.
            [(0, 1, ""), (0, 2, "/4/5"), (1000, 0, "/4/6")]])

    def test_translation_through_the_whole_tool_chain(self):
        p, out = self.run_enc()
        info = json.loads(tool("lfacinfo", "--json", "--text-at", "0", "300", "--text-at", "0",
                               "2000", "--text-at", "0", "8500", "--text-at", "0", "9500",
                               out).stdout)
        got = [None if q["position"] is None else q["position"]["locator"]
               for q in info["text_at"]]
        self.assertEqual(got, [None, "/4/2", None, "/4/6"])

    def test_both_writers_agree_on_what_lfacenc_emits(self):
        d = os.path.join(self.dir.name, "pi%d" % self.n)
        os.mkdir(d)
        p = tool("lfacenc", "--manifest", self.manifest(), "--emit-packaging-input", d,
                 "--report=" + os.path.join(self.dir.name, "rep.json"))
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        out = os.path.join(self.dir.name, "packed.lfac")
        self.assertEqual(pack(d, out).returncode, 0)
        with open(out, "rb") as f:
            c_bytes = f.read()
        self.assertEqual(bytes(build(d)), c_bytes)
        # The chunks lfacenc compressed meet the frame rules, window included.
        for name in os.listdir(d):
            if name.endswith(".zst"):
                with open(os.path.join(d, name), "rb") as f:
                    data = f.read()
                info = zframe.inspect(data)
                self.assertEqual(info.frame_len, len(data))
                self.assertLessEqual(info.window_size, 1 << 23)
                self.assertFalse(info.has_dict_id)

    def test_sentence_granularity_and_the_election(self):
        spans = [{k: v for k, v in sp.items() if k != "words"} for sp in self.SPANS]
        p, out = self.run_enc("--elect-chunk-encryption", "trsc,sync",
                              transcript={"granularity": "sentence", "spans": spans})
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        with open(out, "rb") as f:
            parsed = Parsed(f.read())
        self.assertEqual(parsed.body(b"TRSC")[4], 1)
        self.assertEqual((parsed.section(b"TRSC")[2], parsed.section(b"SYNC")[2]), (2, 2))
        self.assertEqual(parsed.flags & 0x000B, 0x000A)     # TRSC and SYNC, not encrypted
        # The election names a section, so the manifest must have it.
        p, out = self.run_enc("--elect-chunk-encryption", "sync", sync=None)
        self.assertEqual(p.returncode, 2)

    def test_key_granularity_sizes_prot(self):
        p, out = self.run_enc("--key-granularity", "chapter")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        with open(out, "rb") as f:
            prot = Parsed(f.read()).body(b"PROT")
        # scheme 0, granularity 1, key_count 4, and four zeroed slots.
        self.assertEqual(prot, struct.pack("<BBHHH", 0, 1, 0, 4, 0) + bytes(64))

    def test_refusals(self):
        def refused(**over):
            p, out = self.run_enc(**over)
            self.assertEqual(p.returncode, 2, p.stderr.decode())
            self.assertFalse(os.path.exists(out))
            return p.stderr.decode()
        backwards = [self.SPANS[1], self.SPANS[0]]
        self.assertIn("before the one ahead", refused(
            transcript={"granularity": "word", "spans": backwards}))
        bad_word = [dict(self.SPANS[0], words=[{"start": 0, "off": 10, "len": 9}])]
        self.assertIn("inside the text", refused(
            transcript={"granularity": "word", "spans": bad_word}))
        self.assertIn("granularity", refused(
            transcript={"granularity": "syllable", "spans": []}))
        both = [{"audio": 5, "locator": "/2", "kind": "audio_only"}]
        self.assertIn("audio_only anchor has audio and no locator", refused(
            sync=[{"edition_id": "x", "locator_scheme": 1, "anchor_granularity": 1,
                   "content_hash": "00" * 32, "anchors": both}]))
        # The descriptor fields are judged where every packaging input is.
        self.assertIn("class 3", refused(
            sync=[{"edition_id": "x", "locator_scheme": 2, "anchor_granularity": 1,
                   "content_hash": "00" * 32, "anchors": []}]))


if __name__ == "__main__":
    unittest.main()
