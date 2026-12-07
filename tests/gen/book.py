# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""A small book with a transcript and two sync editions, for the text tests.

The audio is the checked-in mono packet fixture. The chunks are checked in
too, under tests/fixtures/chunks/: compressed output depends on the zstd
version and level, and a file rebuilt from recompressed chunks would be
tied to both. Run this file to write them again:

    python book.py --write

What is in each chunk is defined here, and the tests check that the
checked-in bytes still decompress to it.
"""

import hashlib
import os
import sys

from lfacgen import chunks

HERE = os.path.dirname(os.path.abspath(__file__))
CHUNK_DIR = os.path.join(HERE, "..", "fixtures", "chunks")
PACKETS = os.path.join(HERE, "..", "fixtures", "packets", "speech-mono.pkts")

A, T = chunks.AUDIO_ONLY, chunks.TEXT_ONLY

# Media time. Chapter 0 is a parent that shares its start with its first
# child, so its own span is empty and it has no chunk anywhere (A.7).
CHAPTERS = [(0, 0, "Part One"), (0, 1, "Opening"), (4000, 1, "Second"), (9000, 0, "Part Two")]


def _words(text, starts):
    """One word entry per space-separated word: (start_delta, off, len)."""
    out, off = [], 0
    for word, start in zip(text.split(" "), starts):
        n = len(word.encode("utf-8"))
        out.append((start, off, n))
        off += n + 1
    return out


def _span(delta, dur, text, starts):
    return (delta, dur, text, _words(text, starts))


# Per chapter: (start_delta_ms, dur_ms, text, words). Word granularity.
SPANS = {
    1: [_span(20, 1800, "It was a quiet morning.", [0, 300, 600, 800, 1200]),
        _span(2100, 1500, "Nobody had come by yet.", [0, 400, 700, 1000, 1200]),
        # No words: word_count 0 is permitted (A.8).
        (1700, 100, "", [])],
    2: [_span(0, 2200, "Zo\u00eb opened the caf\u00e9 door \u2013 slowly.", [0, 500, 900, 1100, 1500, 1800, 1900]),
        _span(2400, 2000, "Then she stopped.", [0, 600, 1100])],
    # Chapter 3 has a non-empty span and no transcript: an all-zero descriptor.
}

# Per chapter: (audio_delta_ms, aflags, locator). Edition 0 uses EPUB CFI.
ANCHORS_0 = {
    1: [(0, A, b""),                      # a narrator introduction, not in the text
        (1500, 0, b"/4/2[c1]/2"),
        (0, T, b"/4/2[c1]/3"),            # a footnote that is not read aloud
        (1100, 0, b"/4/2[c1]/4"),
        (600, A, b""),                    # an aside
        (400, 0, b"/4/2[c1]/6")],
    2: [(0, 0, b"/4/4/2"), (1500, 0, b"/4/4/4"), (2500, 0, b"/4/4/6")],
    3: [(0, A, b""), (2000, 0, b"/4/6/2")],
}
# Edition 1 uses a private scheme, with locators that are not text.
ANCHORS_1 = {1: [(20, 0, bytes([0x00, 0xFF, 0x80, 0x01])), (2100, 0, bytes([0x00, 0xFF, 0x80, 0x02]))]}

EDITIONS = [
    {"edition_id": "urn:isbn:9780000000001", "locator_scheme": 1, "anchor_granularity": 1,
     "content_hash": "ab" * 32, "anchors": ANCHORS_0},
    # An odd-length edition_id leaves chapter_count and the directory
    # unaligned, which is what A.9's packing is about.
    {"edition_id": "x-private:7", "locator_scheme": 0x80, "anchor_granularity": 2,
     "content_hash": "cd" * 32, "anchors": ANCHORS_1},
]


def big_text():
    """1.5 MB of printable ASCII from a fixed generator. It compresses to
    more than 1 MiB, which is what puts a chunk across a keystream
    segment boundary (A.8)."""
    state = 0x2545F491
    out = bytearray()
    while len(out) < 1500000:
        state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
        out.append(0x20 + (state >> 9) % 95)
    return out.decode("ascii")


def raw_chunks():
    """name -> the uncompressed stream."""
    out = {}
    for k, spans in SPANS.items():
        out["trsc-%d" % k] = chunks.span_stream(spans, word_level=True)
        # The same spans with no word timing, for sentence granularity.
        out["trsc-s-%d" % k] = chunks.span_stream(spans, word_level=False)
    out["trsc-big"] = chunks.span_stream([(20, 12000, big_text(), [])], word_level=False)
    for e, edition in enumerate(EDITIONS):
        for k, anchors in edition["anchors"].items():
            out["sync-%d-%d" % (e, k)] = chunks.anchor_stream(anchors)
    return out


def all_chunk_files():
    """name.zst -> the checked-in compressed bytes, for every fixture."""
    out = {}
    for name in raw_chunks():
        with open(os.path.join(CHUNK_DIR, name + ".zst"), "rb") as f:
            out[name + ".zst"] = f.read()
    return out


def chunk_files():
    """The six chunks the book's own packaging input names."""
    return {n: d for n, d in all_chunk_files().items()
            if n.startswith(("trsc-1", "trsc-2", "sync-"))}


def doc_and_files():
    """A packaging input for the book."""
    raw = raw_chunks()
    files = chunk_files()
    with open(PACKETS, "rb") as f:
        files["audio.pkts"] = f.read()

    def entries(prefix):
        return [{"path": "%s%d.zst" % (prefix, k), "raw_len": len(raw["%s%d" % (prefix, k)])}
                if "%s%d" % (prefix, k) in raw else None for k in range(len(CHAPTERS))]


    doc = {
        "packaging_input_version": 1,
        "header": {"channels": 1, "pre_skip": 960, "duration_ms": 12521, "quantum_ms": 2000},
        "meta": {"title": "A Small Book", "language": "en"},
        "chapters": [{"start_ms": s, "depth": d, "title": t} for s, d, t in CHAPTERS],
        "audio": {"packets": "audio.pkts"},
        "protection": {"key_granularity": "title",
                       "elect_chunk_encryption": {"trsc": False, "sync": False},
                       "protect": None},
        "transcript": {"granularity": 2, "chunks": entries("trsc-")},
        "sync": [{"edition_id": ed["edition_id"], "locator_scheme": ed["locator_scheme"],
                  "anchor_granularity": ed["anchor_granularity"],
                  "content_hash": ed["content_hash"], "chunks": entries("sync-%d-" % e)}
                 for e, ed in enumerate(EDITIONS)],
        "footer": {"total_samples": 600973},
    }
    return doc, files


def write():
    import zstandard
    os.makedirs(CHUNK_DIR, exist_ok=True)
    lines = []
    for name, raw in sorted(raw_chunks().items()):
        data = chunks.compress(raw)
        with open(os.path.join(CHUNK_DIR, name + ".zst"), "wb") as f:
            f.write(data)
        lines.append("| `%s.zst` | %d | %d | `%s` |" % (name, len(data), len(raw),
                                                       hashlib.sha256(data).hexdigest()))
    print("python-zstandard %s, libzstd %s, level 19" % (
        zstandard.__version__, ".".join(map(str, zstandard.ZSTD_VERSION))))
    print("\n".join(lines))


if __name__ == "__main__":
    if sys.argv[1:] == ["--write"]:
        write()
    else:
        sys.exit("usage: python book.py --write")
