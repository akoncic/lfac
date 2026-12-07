# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Protection.

The oracle for the counter construction is the known-answer vectors of A.6
and A.8, not a round trip: a construction that is wrong the same way in
both directions round-trips, and so does a protect that does nothing.
They are checked three ways: in C against the cipher core
(tests/unit/test_crypt.c), in Python against the Python writer
(test_lfacgen.py), and here by requiring the C tools to produce the same
bytes as the Python writer on the files that hold the vectors.

Inputs are the golden definitions (goldens.py): checked-in packets and
checked-in chunks.
"""

import json
import os
import struct
import subprocess
import tempfile
import unittest

import xxhash

import book
import goldens
from lfacgen import rules, seek
from lfacgen.raw import Raw
from test_lfacgen import (AudioVector, ChunkVectorsAndConfinement, Input, Parsed,
                          protected_doc)
from test_reader import ENV, TOOLS
from test_writer import materialize, pack
from test_decoder import HELPERS, wav_data

NOW = rules.ALL
needs_tools = unittest.skipUnless(TOOLS and HELPERS,
                                  "LFAC_TOOLS_DIR and LFAC_TEST_TOOLS_DIR are not set")
PROTECTED = ["protected-title-key", "protected-chapter-keys", "protected-subsample",
             "chunk-encrypted", "chunk-over-1mib"]


def tool(name, *args):
    return subprocess.run([os.path.join(TOOLS, name), *args], capture_output=True, env=ENV,
                          timeout=600)


def xxh(data):
    return xxhash.xxh64_intdigest(bytes(data), seed=0)


class Work:
    def __init__(self):
        self.dir = tempfile.TemporaryDirectory()
        self.n = 0

    def path(self, data=None, suffix=".lfac"):
        self.n += 1
        p = os.path.join(self.dir.name, "f%04d%s" % (self.n, suffix))
        if data is not None:
            with open(p, "wb" if isinstance(data, (bytes, bytearray)) else "w") as f:
                f.write(data)
        return p

    def read(self, path):
        with open(path, "rb") as f:
            return f.read()


def protect_args(inp):
    p = inp.doc["protection"]["protect"]
    scheme = "full" if p["scheme"] == "full" else "subsample=%d" % p["subsample_enc_len"]
    return ["--scheme", scheme, "--nonce", p["nonce"]]


class Case:
    """One protected golden: its canonical form, its protected form (both
    from the Python writer), and its key file."""

    def __init__(self, name, w):
        self.name = name
        self.inp = goldens.get(name)
        self.protected = bytes(self.inp.build())
        self.canonical = bytes(goldens.canonical_of(self.inp).build())
        self.keys = w.path(goldens.keys_of(self.inp), ".keys")
        self.canonical_path = w.path(self.canonical)
        self.protected_path = w.path(self.protected)


CASES = {}
W = None


def setUpModule():
    global W
    if not (TOOLS and HELPERS):
        return
    W = Work()
    for name in PROTECTED:
        CASES[name] = Case(name, W)


def tearDownModule():
    if W is not None:
        W.dir.cleanup()


@needs_tools
class RoundTrip(unittest.TestCase):
    def test_protect_gives_the_python_writers_bytes(self):
        for name, c in CASES.items():
            with self.subTest(name):
                out = W.path()
                p = tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp),
                         c.canonical_path, out)
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                self.assertEqual(W.read(out), c.protected)

    def test_unprotect_reproduces_the_canonical_byte_for_byte(self):
        for name, c in CASES.items():
            with self.subTest(name):
                out = W.path()
                p = tool("lfacunprotect", "--keys", c.keys, c.protected_path, out)
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                self.assertEqual(W.read(out), c.canonical)

    def test_unprotect_then_protect_reproduces_the_protected_file(self):
        c = CASES["protected-chapter-keys"]
        clear, again = W.path(), W.path()
        self.assertEqual(tool("lfacunprotect", "--keys", c.keys, c.protected_path,
                              clear).returncode, 0)
        self.assertEqual(tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp), clear,
                              again).returncode, 0)
        self.assertEqual(W.read(again), c.protected)

    def test_lfacpack_with_protect_gives_the_same_file(self):
        for name, c in CASES.items():
            with self.subTest(name), tempfile.TemporaryDirectory() as d:
                materialize(c.inp, d)
                out = os.path.join(d, "o.lfac")
                self.assertEqual(pack(d, out).returncode, 0)
                self.assertEqual(W.read(out), c.protected)

    def test_in_place(self):
        c = CASES["chunk-encrypted"]
        path = W.path(c.canonical)
        p = tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp), "--in-place", path)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        self.assertEqual(W.read(path), c.protected)
        self.assertEqual(tool("lfacunprotect", "--keys", c.keys, "--in-place", path).returncode,
                         0)
        self.assertEqual(W.read(path), c.canonical)
        # No temporary file is left beside it.
        base = os.path.basename(path)
        self.assertEqual([n for n in os.listdir(W.dir.name) if n.startswith(base)], [base])


def allowed_ranges(canonical, inp):
    """The byte ranges protection may change, as [lo, hi)
    pairs, worked out from the canonical file alone."""
    f = Parsed(canonical)
    out = [(0x06, 0x08), (0x34, 0x3C), (0x3C, 0x40)]       # flags, nonce, CRC
    prot = f.section(b"PROT")[3]
    key_count = struct.unpack_from("<H", canonical, prot + 4)[0]
    out += [(prot, prot + 1), (prot + 2, prot + 4), (prot + 8, prot + 8 + 16 * key_count)]
    audi = f.section(b"AUDI")
    o, end = audi[3], audi[3] + audi[4]
    payloads = []
    while o < end:
        plen = struct.unpack_from("<H", canonical, o)[0]
        payloads.append((o + 2, o + 2 + plen))             # never the length prefix
        o += 2 + plen
    out += payloads
    elect = inp.doc["protection"]["elect_chunk_encryption"]
    n = len(inp.doc["chapters"])
    chunks = []
    if elect["trsc"]:
        t = f.section(b"TRSC")[3]
        chunks += [struct.unpack_from("<QI", canonical, t + 8 + 16 * k) for k in range(n)]
    if elect["sync"]:
        body = f.section(b"SYNC")
        o = body[3] + 8
        for _ in range(struct.unpack_from("<H", canonical, body[3])[0]):
            o += 36 + struct.unpack_from("<H", canonical, o + 2)[0] + 4
            chunks += [struct.unpack_from("<QI", canonical, o + 16 * k) for k in range(n)]
            o += 16 * n
    out += [(off, off + comp_len) for off, comp_len in chunks if comp_len]   # not the padding
    rec02 = next(r for r in f.records if r[0] == 0x02)
    out.append((rec02[2], rec02[2] + rec02[3]))
    out.append((len(canonical) - 8, len(canonical)))       # the footer hash
    return out, payloads


@needs_tools
class Confinement(unittest.TestCase):
    """The headline invariant: protection changes no length and no offset,
    and every byte that differs lies in a short, fixed list of places."""

    def test_every_difference_is_confined(self):
        for name, c in CASES.items():
            with self.subTest(name):
                out = W.path()
                self.assertEqual(tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp),
                                      c.canonical_path, out).returncode, 0)
                got = W.read(out)
                self.assertEqual(len(got), len(c.canonical))
                ranges, _ = allowed_ranges(c.canonical, c.inp)
                allowed = bytearray(len(got))
                for lo, hi in ranges:
                    allowed[lo:hi] = b"\x01" * (hi - lo)
                diff = [i for i in range(len(got)) if got[i] != c.canonical[i]]
                self.assertTrue(diff)
                outside = [i for i in diff if not allowed[i]]
                self.assertEqual(outside, [])
                # A strict subset: CTR output coincides with plaintext on
                # about one byte in 256.
                self.assertLess(len(diff), sum(allowed))

    def test_the_navigation_core_outside_prot_is_untouched(self):
        # sflags is not in the difference set: the election was written
        # at packaging time.
        c = CASES["chunk-encrypted"]
        a, b = Parsed(c.canonical), Parsed(c.protected)
        self.assertEqual([s[:3] + s[4:] for s in a.sections], [s[:3] + s[4:] for s in b.sections])
        for tag in (b"META", b"CHAP", b"TRSC", b"SYNC", b"SEEK"):
            self.assertEqual(a.body(tag), b.body(tag))
        self.assertEqual(a.section(b"TRSC")[2], 0x2)

    def test_subsample_leaves_the_rest_of_each_payload_clear(self):
        c = CASES["protected-subsample"]
        _, payloads = allowed_ranges(c.canonical, c.inp)
        changed = 0
        for lo, hi in payloads:
            self.assertEqual(c.protected[lo + 16:hi], c.canonical[lo + 16:hi])
            changed += c.protected[lo:min(lo + 16, hi)] != c.canonical[lo:min(lo + 16, hi)]
            # A.6: a packet shorter than subsample_enc_len is encrypted
            # in full, and its length prefix is never touched.
            self.assertEqual(c.protected[lo - 2:lo], c.canonical[lo - 2:lo])
        self.assertGreater(changed, len(payloads) * 0.95)
        self.assertTrue(any(hi - lo < 16 for lo, hi in payloads))     # the DTX records

    def test_every_field_changed_to_its_value(self):
        # A protect that did nothing would pass a round trip and a
        # confinement check. It fails this.
        for name, c in CASES.items():
            with self.subTest(name):
                p = c.inp.doc["protection"]["protect"]
                out = W.path()
                tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp), c.canonical_path, out)
                f = Parsed(W.read(out))
                clear = Parsed(c.canonical)
                self.assertEqual(clear.flags & 1, 0)
                self.assertEqual(f.flags, clear.flags | 1)
                self.assertEqual(f.nonce, bytes.fromhex(p["nonce"]))
                self.assertEqual(clear.nonce, bytes(8))
                prot, was = f.body(b"PROT"), clear.body(b"PROT")
                scheme, gran, sub, count, reserved = struct.unpack_from("<BBHHH", prot, 0)
                self.assertEqual(scheme, 1 if p["scheme"] == "full" else 2)
                self.assertEqual(sub, p.get("subsample_enc_len", 0))
                # key_granularity and key_count are not touched (A.6, step 2).
                self.assertEqual((gran, count, reserved), struct.unpack_from("<xBxxHH", was, 0))
                self.assertEqual(prot[8:], b"".join(bytes.fromhex(k["key_id"])
                                                    for k in p["keys"]))
                self.assertEqual(was[8:], bytes(16 * count))
                self.assertNotEqual(f.body(b"AUDI"), clear.body(b"AUDI"))

    def test_checksums_verify_when_recomputed_from_the_bytes(self):
        for name, c in CASES.items():
            with self.subTest(name):
                out = W.path()
                tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp), c.canonical_path, out)
                data = W.read(out)
                f = Parsed(data)
                rec = f.record(0x02)
                whole, count = struct.unpack_from("<QH", rec, 0)
                self.assertEqual(whole, xxh(data[:f.footer_off]))
                self.assertEqual(count, len(f.sections))
                for i, (tag, off, _, _, _, framed) in enumerate(f.sections):
                    got_tag, got = struct.unpack_from("<4sQ", rec, 10 + 12 * i)
                    self.assertEqual((got_tag, got), (tag, xxh(data[off:off + framed])))
                self.assertEqual(struct.unpack_from("<Q", data, len(data) - 8)[0],
                                 xxh(data[f.footer_off:len(data) - 30]))
                import zlib
                self.assertEqual(f.crc, zlib.crc32(data[:0x3C]))


@needs_tools
class Vectors(unittest.TestCase):
    """The files that hold A.6's and A.8's vectors, through the C tools.
    test_lfacgen checks the vectors themselves on the Python writer's
    output, so equal bytes here means the C tools reproduce them."""

    def c_protect(self, doc, files):
        with tempfile.TemporaryDirectory() as d:
            materialize(Input(doc, files), d)
            out = os.path.join(d, "o.lfac")
            p = pack(d, out)
            self.assertEqual(p.returncode, 0, p.stderr.decode())
            return W.read(out)

    def test_the_audio_vector(self):
        AudioVector.setUpClass()
        for args in ((), ("subsample", 16)):
            doc = protected_doc(AudioVector.doc, *args)
            data = self.c_protect(doc, AudioVector.files)
            body = Parsed(data).body(b"AUDI")
            want = AudioVector.CIPHERTEXT if not args else (
                AudioVector.CIPHERTEXT[:16] + bytes(range(16, 40)))
            # Packet s = 593 096, a payload of 00 01 .. 27.
            self.assertEqual(body[-40:], want)
            self.assertEqual(body[-42:-40], struct.pack("<H", 40))

    def test_the_chunk_vectors(self):
        ChunkVectorsAndConfinement.setUpClass()
        v = ChunkVectorsAndConfinement
        doc = protected_doc(Input(None, None).doc if False else self._doc(v))
        got = self.c_protect(doc, v.files)
        self.assertEqual(got, bytes(v.prot))
        # And directly, from the C output: the four keystream blocks.
        t = Parsed(bytes(v.clear))
        trsc = t.section(b"TRSC")[3]
        off, comp_len = struct.unpack_from("<QI", v.clear, trsc + 8 + 16 * 3)
        ks = lambda at: bytes(a ^ b for a, b in zip(v.clear[off + at:off + at + 16],
                                                    got[off + at:off + at + 16]))
        self.assertGreater(comp_len, 1048576 + 16)
        self.assertEqual(ks(0), bytes.fromhex("a7d5cdf078d249555bcee69676803fdc"))
        self.assertEqual(ks(1048560), bytes.fromhex("922d4f932635f2d6ee8a2e1bd8df9fea"))
        self.assertEqual(ks(1048576), bytes.fromhex("5935fcc2987d2db0c0c632705b4b1cf8"))

    def _doc(self, v):
        # The document ChunkVectorsAndConfinement built, recovered from
        # its class: it keeps the files and both outputs, not the doc.
        return v.doc

    def test_a_chunk_over_one_mebibyte(self):
        c = CASES["chunk-over-1mib"]
        out = W.path()
        tool("lfacprotect", "--keys", c.keys, *protect_args(c.inp), c.canonical_path, out)
        got = W.read(out)
        f = Parsed(c.canonical)
        off, comp_len = struct.unpack_from("<QI", c.canonical, f.section(b"TRSC")[3] + 8)
        self.assertGreater(comp_len, 1 << 20)
        ks = lambda at: bytes(a ^ b for a, b in zip(c.canonical[off + at:off + at + 16],
                                                    got[off + at:off + at + 16]))
        # The round trip alone would not catch reuse: reused keystream
        # decrypts what it encrypted. This does.
        self.assertNotEqual(ks(1 << 20), ks(0))
        self.assertNotEqual(ks((1 << 20) - 16), ks(0))
        back = W.path()
        self.assertEqual(tool("lfacunprotect", "--keys", c.keys, out, back).returncode, 0)
        self.assertEqual(W.read(back), c.canonical)


@needs_tools
class Decoding(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.pkts = W.path(book.doc_and_files()[1]["audio.pkts"], ".pkts")

    def dec(self, path, *flags):
        out = W.path(suffix=".wav")
        p = tool("lfacdec", *flags, path, out)
        return p, (wav_data(out)[1] if p.returncode == 0 else None), out

    def ref(self, first_record, discard, count):
        p = subprocess.run([os.path.join(HELPERS, "refdecode"), self.pkts, "1",
                            str(first_record), str(discard), str(count)],
                           capture_output=True, timeout=120)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        return p.stdout

    def test_a_whole_protected_file_decodes_to_what_its_canonical_does(self):
        for name in ("protected-title-key", "protected-chapter-keys", "protected-subsample"):
            with self.subTest(name):
                c = CASES[name]
                p, got, _ = self.dec(c.protected_path, "--keys", c.keys)
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                # The per-chapter file changes key four times on the way.
                self.assertEqual(got, self.dec(c.canonical_path)[1])
                self.assertEqual(got, self.ref(0, 0, 600973))

    def test_decrypt_after_seek_reference_equality(self):
        # The decoder's check, on a protected file: bit-identical to a fresh decode
        # of the cleartext packets from the decode-start packet A.11 gives.
        c = CASES["protected-chapter-keys"]
        f = Parsed(c.canonical)
        starts = [ch["start_ms"] for ch in c.inp.doc["chapters"]]
        entries = list(seek.entries(12521, 2000, starts, f.packet_offsets()))
        for t in (0, 1, 1999, 2000, 2001, 2500, 3999, 4000, 4010, 4019, 7777, 9000, 12520):
            with self.subTest(t=t):
                i = t // 2000
                start_ms = i * 2000 + entries[i][1]
                count = min(1500 * 48, 600973 - t * 48)
                p, got, _ = self.dec(c.protected_path, "--keys", c.keys, "--start", str(t),
                                     "--duration", "1500")
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                self.assertEqual(got, self.ref(start_ms // 20, (t - start_ms) * 48, count))

    def test_the_sequence_number_comes_from_the_entry(self):
        # s = (i x quantum_ms + ts_adjust_ms) / 20 (A.11): the entry gives
        # the decode-start packet's sequence number, with no walk from
        # packet 0 to count records.
        c = CASES["protected-title-key"]
        f = Parsed(c.protected)
        p = tool("lfacinfo", "--json", "--seek", "9000", c.protected_path)
        sp = json.loads(p.stdout)["seeks"][0]
        # Entry 4: nominal 8000 ms, pre-roll 4, so packet 396 at 7920 ms.
        self.assertEqual((sp["entry"], sp["decode_start_ms"], sp["sequence"]), (4, 7920, 396))
        self.assertEqual(sp["record_off"], f.section(b"AUDI")[3] + f.packet_offsets()[396])

    def test_a_client_with_one_chapters_key(self):
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        only2 = W.path("%s %s\n" % (keys[2]["key_id"], keys[2]["key"]), ".keys")
        # Chapter 2 starts at 2001 ms, so P(2) = 100. A seek to 2500 uses
        # entry 1, whose decode-start packet is 96, in chapter 1.
        p, got, _ = self.dec(c.protected_path, "--keys", only2, "--start", "2500",
                             "--duration", "1000")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        # A.11: walk to P(k) and start there. The pre-roll is what is left.
        self.assertEqual(got, self.ref(100, (2500 - 2000) * 48, 1000 * 48))
        # A client holding both keys decodes from the decode-start packet.
        both = W.path("".join("%s %s\n" % (k["key_id"], k["key"]) for k in keys[1:3]), ".keys")
        p, got_both, _ = self.dec(c.protected_path, "--keys", both, "--start", "2500",
                                  "--duration", "1000")
        self.assertEqual(got_both, self.ref(96, (2500 - 1920) * 48, 1000 * 48))
        # The two outputs happen to be equal here: the boundary is in a
        # pause and both decodes have converged 500 ms on. What tells the
        # two paths apart is that the one-key client cannot decrypt
        # packets 96 to 99 at all, and still succeeds.

    def test_the_first_millisecond_of_a_chapter_with_only_its_key(self):
        # 2001 ms is one millisecond into packet 100, which is P(2). The
        # entry is entry 1 again. There is no pre-roll at all.
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        only2 = W.path("%s %s\n" % (keys[2]["key_id"], keys[2]["key"]), ".keys")
        p, got, _ = self.dec(c.protected_path, "--keys", only2, "--start", "2001",
                             "--duration", "500")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        self.assertEqual(got, self.ref(100, 48, 500 * 48))

    def test_a_whole_file_decode_with_some_keys_fails_and_lists_chapters(self):
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        only2 = W.path("%s %s\n" % (keys[2]["key_id"], keys[2]["key"]), ".keys")
        p, got, out = self.dec(c.protected_path, "--keys", only2)
        self.assertEqual(p.returncode, 2)
        # Chapter 0 has no packets of its own, so it needs no key.
        self.assertIn("no key for chapter 1, 3, 4", p.stderr.decode())
        self.assertFalse(os.path.exists(out))
        # A seek into a chapter whose key is not held fails too.
        p, _, _ = self.dec(c.protected_path, "--keys", only2, "--start", "5000")
        self.assertEqual(p.returncode, 2)

    def test_chapters_decodes_just_the_named_ones(self):
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        only2 = W.path("%s %s\n" % (keys[2]["key_id"], keys[2]["key"]), ".keys")
        # Chapter 2 is [2001, 4010) ms. Packet 200 holds 4000 to 4020 and
        # belongs to chapter 3's key (A.6), so with only chapter 2's key
        # the chapter ends at 4000 ms: 10 ms early, and the tool says so.
        p, got, _ = self.dec(c.protected_path, "--keys", only2, "--chapters", "2")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        self.assertIn("ends 480 samples early", p.stderr.decode())
        count = 200 * 960 - 2001 * 48
        self.assertEqual(got, self.ref(100, 48, count))
        # With the next chapter's key as well, it is whole.
        k23 = W.path("".join("%s %s\n" % (k["key_id"], k["key"]) for k in keys[2:4]), ".keys")
        p, got, _ = self.dec(c.protected_path, "--keys", k23, "--chapters", "2")
        self.assertEqual(got, self.ref(100, 48, (4010 - 2001) * 48))
        # Two chapters, in the order asked for.
        p, got, _ = self.dec(c.protected_path, "--keys", c.keys, "--chapters", "4,2")
        # Chapter 4 starts at 9000 ms. Entry 4, at 8000, is in chapter 3,
        # so with every key the decode starts at its packet 396.
        # Chapter 2 likewise now starts from entry 1's packet 96, since the
        # key for chapter 1 is held.
        self.assertEqual(got, self.ref(396, (9000 - 7920) * 48, 600973 - 9000 * 48) +
                         self.ref(96, (2001 - 1920) * 48, (4010 - 2001) * 48))

    def test_keys_are_matched_by_id(self):
        c = CASES["protected-title-key"]
        key = c.inp.doc["protection"]["protect"]["keys"][0]
        # The right key under the wrong ID is not used.
        wrong_id = W.path("%s %s\n" % ("99" * 16, key["key"]), ".keys")
        p, _, out = self.dec(c.protected_path, "--keys", wrong_id)
        self.assertEqual(p.returncode, 2)
        self.assertIn("no key", p.stderr.decode())
        # Extra keys, in any order, do no harm.
        extra = W.path("# a comment\n%s %s\n\n%s %s\n" % ("99" * 16, "00" * 16, key["key_id"],
                                                       key["key"]), ".keys")
        p, got, _ = self.dec(c.protected_path, "--keys", extra)
        self.assertEqual(got, self.dec(c.canonical_path)[1])

    def test_a_wrong_key_does_not_decode_to_the_program(self):
        c = CASES["protected-title-key"]
        key = c.inp.doc["protection"]["protect"]["keys"][0]
        bad = W.path("%s %s\n" % (key["key_id"], "ff" * 16), ".keys")
        p, got, _ = self.dec(c.protected_path, "--keys", bad)
        self.assertIn(p.returncode, (0, 2))
        if p.returncode == 0:
            self.assertNotEqual(got, self.dec(c.canonical_path)[1])

    def test_keys_on_an_unprotected_file_change_nothing(self):
        c = CASES["protected-title-key"]
        self.assertEqual(self.dec(c.canonical_path, "--keys", c.keys)[1],
                         self.dec(c.canonical_path)[1])

    def test_a_malformed_key_file(self):
        c = CASES["protected-title-key"]
        bad = W.path("not hex at all\n", ".keys")
        p, _, _ = self.dec(c.protected_path, "--keys", bad)
        self.assertEqual(p.returncode, 3)
        self.assertIn("line 1", p.stderr.decode())


@needs_tools
class EncryptedChunks(unittest.TestCase):
    def text(self, path, *flags):
        p = tool("lfacinfo", "--json", "--text", *flags, path)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        return json.loads(p.stdout)["text"]

    def test_with_the_key_the_text_is_what_the_canonical_holds(self):
        c = CASES["chunk-encrypted"]
        self.assertEqual(self.text(c.protected_path, "--keys", c.keys),
                         self.text(c.canonical_path))
        # And it is the book's text, not merely the same failure twice.
        t = self.text(c.protected_path, "--keys", c.keys)
        self.assertEqual(len(t["transcript"]["chapters"][1]["spans"]), len(book.SPANS[1]))
        self.assertEqual(len(t["editions"][0]["chapters"][1]["anchors"]),
                         len(book.ANCHORS_0[1]))

    def test_text_scope_is_audio_scope(self):
        # A.8: a licence for chapter k's key decrypts chapter k's
        # transcript and sync chunks, and nothing else.
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        only1 = W.path("%s %s\n" % (keys[1]["key_id"], keys[1]["key"]), ".keys")
        t = self.text(c.protected_path, "--keys", only1)
        status = [ch["status"] for ch in t["transcript"]["chapters"]]
        self.assertEqual(status, ["ok", "ok", "key not supplied", "ok", "ok"])
        self.assertEqual([ch["present"] for ch in t["transcript"]["chapters"]],
                         [False, True, False, False, False])
        self.assertEqual([ch["status"] for ch in t["editions"][0]["chapters"]],
                         ["ok", "ok", "key not supplied", "ok", "key not supplied"])

    def test_translation_through_an_encrypted_chunk(self):
        c = CASES["chunk-encrypted"]
        p = tool("lfacinfo", "--json", "--keys", c.keys, "--text-at", "0", "2000",
                 c.protected_path)
        self.assertEqual(json.loads(p.stdout)["text_at"][0]["position"]["locator"],
                         "/4/2[c1]/2")


@needs_tools
class Conformance(unittest.TestCase):
    def conform(self, path, *flags):
        p = tool("lfacconform", "--json", *flags, path)
        self.assertIn(p.returncode, (0, 1, 4), p.stderr.decode())
        return json.loads(p.stdout), p.returncode

    def test_every_rule_is_implemented(self):
        out, _ = self.conform(CASES["protected-title-key"].canonical_path)
        self.assertEqual(out["rules_implemented"], 56)
        self.assertEqual(out["not_implemented"], [])
        self.assertEqual(NOW, frozenset(rules.NEEDS))

    def test_with_keys_every_rule_is_evaluated(self):
        for name, c in CASES.items():
            with self.subTest(name):
                out, code = self.conform(c.protected_path, "--keys", c.keys)
                self.assertEqual((out["verdict"], code), ("conforming", 0), out["fail"])
                self.assertEqual(out["not_evaluated"], [])
                self.assertEqual(set(out["pass"]), NOW)

    def test_without_keys_the_check_is_incomplete(self):
        for name, c in CASES.items():
            with self.subTest(name):
                elect = c.inp.doc["protection"]["elect_chunk_encryption"]
                out, code = self.conform(c.protected_path)
                self.assertEqual(out["fail"], [])
                self.assertEqual((out["verdict"], code), ("incomplete", 4))
                self.assertEqual(
                    {n["rule"] for n in out["not_evaluated"]},
                    rules.not_evaluated([], NOW, has_sync=bool(c.inp.doc["sync"]),
                                        encrypted_without_keys=True,
                                        ciphertext_chunks=elect["trsc"] or elect["sync"]))
                # The structural rule needs no key.
                self.assertIn("CHUNK-ENC-CONJUNCTION", out["pass"])

    def test_some_keys_is_still_incomplete(self):
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        some = W.path("%s %s\n" % (keys[1]["key_id"], keys[1]["key"]), ".keys")
        out, code = self.conform(c.protected_path, "--keys", some)
        self.assertEqual((out["verdict"], code), ("incomplete", 4))
        self.assertEqual(out["fail"], [])

    def test_a_wrong_key_shows_up_as_a_failure(self):
        c = CASES["chunk-encrypted"]
        key = c.inp.doc["protection"]["protect"]["keys"][0]
        bad = W.path("%s %s\n" % (key["key_id"], "ff" * 16), ".keys")
        out, _ = self.conform(c.protected_path, "--keys", bad)
        self.assertIn("CHUNK-ZSTD-FRAME", {f["rule"] for f in out["fail"]})

    def test_ciphertext_where_cleartext_is_declared(self):
        # The chunks are encrypted, and the election bit says they are not.
        c = CASES["chunk-encrypted"]
        r = Raw(c.protected)
        r.section(b"TRSC").sflags = 0
        out, _ = self.conform(W.path(r.assemble()))
        must_fail = ["CHUNK-ENC-CONJUNCTION", "CHUNK-ZSTD-FRAME"]
        self.assertEqual({f["rule"] for f in out["fail"]}, set(must_fail), out["fail"])
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated(must_fail, NOW, has_sync=True,
                                             encrypted_without_keys=True))

    def test_cleartext_where_ciphertext_is_declared(self):
        # A protected file whose TRSC claims the election, with chunks
        # that were never encrypted. Testing sflags alone would try to
        # decrypt cleartext (A.8).
        c = CASES["protected-title-key"]
        r = Raw(c.protected)
        r.section(b"TRSC").sflags = 2
        out, _ = self.conform(W.path(r.assemble()))
        must_fail = ["CHUNK-ENC-CONJUNCTION"]
        self.assertEqual({f["rule"] for f in out["fail"]}, set(must_fail), out["fail"])
        self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                         rules.not_evaluated(must_fail, NOW, has_sync=True,
                                             encrypted_without_keys=True,
                                             ciphertext_chunks=True))

    def test_the_election_alone_does_not_make_ciphertext(self):
        # Unprotected, with the election: chunks are cleartext, and the
        # rule passes because it tests both conditions.
        c = CASES["chunk-encrypted"]
        out, code = self.conform(c.canonical_path)
        self.assertEqual((out["verdict"], code), ("conforming", 0))


@needs_tools
class Refusals(unittest.TestCase):
    def test_protecting_twice_and_unprotecting_a_clear_file(self):
        c = CASES["protected-title-key"]
        out = W.path()
        p = tool("lfacprotect", "--keys", c.keys, "--nonce", goldens.NONCE, c.protected_path, out)
        self.assertEqual(p.returncode, 2)
        self.assertFalse(os.path.exists(out))
        p = tool("lfacunprotect", "--keys", c.keys, c.canonical_path, out)
        self.assertEqual(p.returncode, 2)
        self.assertFalse(os.path.exists(out))

    def test_the_keys_must_fit_the_key_slots(self):
        c = CASES["protected-chapter-keys"]     # five slots
        one = CASES["protected-title-key"].keys
        path = W.path(c.canonical)
        p = tool("lfacprotect", "--keys", one, "--nonce", goldens.NONCE, "--in-place", path)
        self.assertEqual(p.returncode, 2)
        # In place, and refused: the original is exactly as it was.
        self.assertEqual(W.read(path), c.canonical)

    def test_unprotect_needs_every_key(self):
        c = CASES["protected-chapter-keys"]
        keys = c.inp.doc["protection"]["protect"]["keys"]
        four = W.path("".join("%s %s\n" % (k["key_id"], k["key"]) for k in keys[:4]), ".keys")
        path = W.path(c.protected)
        p = tool("lfacunprotect", "--keys", four, "--in-place", path)
        self.assertEqual(p.returncode, 2)
        self.assertEqual(W.read(path), c.protected)

    def test_a_damaged_footer_is_refused(self):
        c = CASES["protected-title-key"]
        r = Raw(c.canonical)
        r.end_hash_xor = 1
        out = W.path()
        p = tool("lfacprotect", "--keys", c.keys, "--nonce", goldens.NONCE,
                 W.path(r.assemble()), out)
        self.assertEqual(p.returncode, 2)
        self.assertFalse(os.path.exists(out))

    def test_usage(self):
        c = CASES["protected-title-key"]
        for args in (["--nonce", "abc"], ["--scheme", "subsample=8"], ["--scheme", "half"]):
            p = tool("lfacprotect", "--keys", c.keys, *args, c.canonical_path, W.path())
            self.assertEqual(p.returncode, 3, args)

    def test_a_random_nonce_is_printed_and_reproduces_the_run(self):
        c = CASES["protected-title-key"]
        a, b = W.path(), W.path()
        p = tool("lfacprotect", "--keys", c.keys, c.canonical_path, a)
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        nonce = p.stdout.decode().split()[1]
        self.assertEqual(len(nonce), 16)
        self.assertNotEqual(nonce, "00" * 8)
        self.assertEqual(Parsed(W.read(a)).nonce.hex(), nonce)
        self.assertEqual(tool("lfacprotect", "--keys", c.keys, "--nonce", nonce,
                              c.canonical_path, b).returncode, 0)
        self.assertEqual(W.read(a), W.read(b))
        # Two runs do not share a nonce.
        p2 = tool("lfacprotect", "--keys", c.keys, c.canonical_path, W.path())
        self.assertNotEqual(p2.stdout, p.stdout)


if __name__ == "__main__":
    unittest.main()
