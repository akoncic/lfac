# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Seed inputs for the fuzz targets in tests/fuzz.

Each target takes its input in the shape tests/fuzz/fuzz_common.h
describes. The seeds here are valid or nearly valid inputs in that shape,
cut out of the golden definitions and the book, so a fuzzer starts from
inputs that already reach deep into each parser.

    python fuzzseeds.py --write <dir>     one subdirectory per target
"""

import os
import struct
import sys

import xxhash

import book
import goldens
from lfacgen import chunks
from test_lfacgen import Parsed

TARGETS = ("header", "meta", "nav", "text_dirs", "chunk_streams", "footer")

# The fixed parts of the file a target builds around its input. They must
# match fuzz_common.h.
N_RECORDS, DURATION_MS = 300, 6000
META, PROT = b"\xa0", bytes([0, 0, 0, 0, 1, 0, 0, 0]) + bytes(16)
CHAP2 = (struct.pack("<I", 2) + struct.pack("<QIBBH", 0, 0, 0, 0, 1) + b"a"
         + struct.pack("<QIBBH", 3000, 1, 0, 0, 1) + b"b")
SEEK4 = struct.pack("<II", 2000, 4) + bytes(48)
AUDI = b"\x01\x00\x08" * N_RECORDS


def framed(n):
    return 16 + n + (-n % 8)


def parts(*bodies):
    """Every part but the last gets a u16 length in front."""
    out = b""
    for b in bodies[:-1]:
        out += struct.pack("<H", len(b)) + b
    return out + bodies[-1]


def small_goldens():
    for name, _ in goldens.GOLDENS:
        if name != "chunk-over-1mib":
            yield name, bytes(goldens.get(name).build())


def header_seeds():
    for _, data in small_goldens():
        yield data
        yield data[:64]
        yield data[:len(data) // 2]


def meta_seeds():
    seen = set()
    for _, data in small_goldens():
        body = Parsed(data).body(b"META")
        if body not in seen:
            seen.add(body)
            yield body
    yield b"\xa0"
    # Nested and unknown values, which the reader must walk and keep.
    yield bytes.fromhex("a2657469746c6561546378797a82a1616101f93c00")
    yield bytes.fromhex("a1617881818181818181818100")


def nav_seeds():
    # A table and index that fit the file the target builds: 300 records,
    # chapters at 0 and 3000 ms.
    entries = b""
    for i, (pkt, adj, roll) in enumerate([(0, 0, 0), (96, -80, 4), (196, -80, 4), (295, -100, 5)]):
        entries += struct.pack("<QhBB", 3 * pkt, adj, roll, 0)
    seek = struct.pack("<II", 2000, 4) + entries
    yield parts(CHAP2, PROT, seek)
    protected = bytes([1, 0, 0, 0, 1, 0, 0, 0]) + bytes(16)
    yield parts(CHAP2, protected, seek)
    per_chapter = bytes([2, 1, 16, 0, 2, 0, 0, 0]) + bytes(32)
    yield parts(CHAP2, per_chapter, seek)
    for _, data in small_goldens():
        f = Parsed(data)
        yield parts(f.body(b"CHAP"), f.body(b"PROT"), f.body(b"SEEK"))


def text_dirs_seeds():
    raw = book.raw_chunks()
    files = book.all_chunk_files()
    edition_id = b"urn:isbn:1"
    trsc_len = 8 + 16 * 2
    sync_len = 8 + 40 + len(edition_id) + 16 * 2
    for gran, name in ((2, "trsc-1"), (1, "trsc-s-1")):
        t_chunk, s_chunk = files[name + ".zst"], files["sync-0-1.zst"]
        # Where CDAT's body lands in the file the target builds.
        cdat = (64 + framed(len(META)) + framed(len(PROT)) + framed(len(CHAP2))
                + framed(trsc_len) + framed(sync_len) + framed(len(SEEK4)) + framed(len(AUDI))
                + 16)
        s_off = cdat + len(t_chunk) + (-len(t_chunk) % 8)
        trsc = (struct.pack("<IB3x", 2, gran) + bytes(16)
                + struct.pack("<QII", cdat, len(t_chunk), len(raw[name])))
        sync = (struct.pack("<H6x", 1) + struct.pack("<BBH", 1, 1, len(edition_id)) + bytes(32)
                + edition_id + struct.pack("<I", 2) + bytes(16)
                + struct.pack("<QII", s_off, len(s_chunk), len(raw["sync-0-1"])))
        body = t_chunk + bytes(-len(t_chunk) % 8) + s_chunk
        assert len(trsc) == trsc_len and len(sync) == sync_len
        yield parts(trsc, sync, body)
    yield parts(struct.pack("<IB3x", 2, 1) + bytes(32), struct.pack("<H6x", 0), b"")
    for _, data in small_goldens():
        f = Parsed(data)
        tags = [s[0] for s in f.sections]
        if b"CDAT" in tags:
            yield parts(f.body(b"TRSC") if b"TRSC" in tags else b"",
                        f.body(b"SYNC") if b"SYNC" in tags else b"", f.body(b"CDAT"))


def chunk_stream_seeds():
    for name, raw in book.raw_chunks().items():
        if name != "trsc-big":
            yield raw
            comp = chunks.compress(raw)
            # The target also reads its input as u32 raw_len, then a frame.
            yield struct.pack("<I", len(raw)) + comp
    yield b""
    yield chunks.anchor_stream([(0, 1, b""), (5, 0, b"/2"), (0, 2, b"/3")])


def footer_seeds():
    # A footer that verifies in the file the target builds.
    footer_off = (64 + framed(len(META)) + framed(len(PROT)) + framed(len(CHAP2))
                  + framed(len(SEEK4)) + framed(len(AUDI)))
    for records in (b"", struct.pack("<BBIQ", 0x05, 0, 8, 287731),
                    struct.pack("<BBIHHI", 0x06, 0, 8, 150, 0, 0)
                    + struct.pack("<BBI", 0x80, 0, 3) + b"abc"):
        body_len = len(records) + 30
        hashed = struct.pack("<4sIQ", b"FOOT", 0, body_len) + records
        yield records + struct.pack("<BBI", 0, 0, 24) + b"LFACEND." + struct.pack(
            "<QQ", footer_off, xxhash.xxh64_intdigest(hashed, seed=0))
    for _, data in small_goldens():
        f = Parsed(data)
        yield data[f.foot[1]:]


def seeds():
    return {"header": list(header_seeds()), "meta": list(meta_seeds()),
            "nav": list(nav_seeds()), "text_dirs": list(text_dirs_seeds()),
            "chunk_streams": list(chunk_stream_seeds()), "footer": list(footer_seeds())}


def main(argv):
    if len(argv) != 2 or argv[0] != "--write":
        sys.exit("usage: python fuzzseeds.py --write <dir>")
    for target, items in seeds().items():
        d = os.path.join(argv[1], target)
        os.makedirs(d, exist_ok=True)
        for i, data in enumerate(items):
            with open(os.path.join(d, "seed-%03d" % i), "wb") as f:
                f.write(data)
        print("%-14s %3d seeds" % (target, len(items)))


if __name__ == "__main__":
    main(sys.argv[1:])
