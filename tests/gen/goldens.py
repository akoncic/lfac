# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The golden files: what each is built from.

A golden is a file both writers agree on. Each entry here is a packaging
input made only of checked-in bytes: the Opus packets under
tests/fixtures/packets and the compressed chunks under
tests/fixtures/chunks. Nothing is encoded or compressed to build one, so
no libopus or zstd change can re-base a golden.

    python goldens.py --write     build with both writers, check, and freeze
    python goldens.py --check     the same, without writing

The files are frozen. --write refuses to
replace a golden whose bytes would change, unless --rebase is given. A
change to a golden's bytes is a bug or a deliberate, documented spec
change. It is never a routine re-baseline.
"""

import copy
import hashlib
import json
import os
import subprocess
import sys
import tempfile

import book
from lfacgen import build
from test_lfacgen import Input

HERE = os.path.dirname(os.path.abspath(__file__))
GOLDEN_DIR = os.path.join(HERE, "..", "golden")

NONCE = "a0a1a2a3a4a5a6a7"                       # A.6's vector nonce
TITLE_KEY = [{"key_id": "11" * 16, "key": "000102030405060708090a0b0c0d0e0f"}]


def chapter_keys(n):
    return [{"key_id": "%02x" % (0xC0 + k) * 16, "key": "%02x" % (0x40 + k) * 16}
            for k in range(n)]


def base(chapters=((0, 0, "Only"),), transcript=False, sync=False, footer=None):
    doc, files = book.doc_and_files()
    doc["chapters"] = [{"start_ms": s, "depth": d, "title": t} for s, d, t in chapters]
    if not transcript:
        del doc["transcript"]
    if not sync:
        doc["sync"] = []
    doc["footer"] = {"total_samples": 600973} if footer is None else footer
    files = {n: d for n, d in files.items()
             if n == "audio.pkts" or (transcript and n.startswith("trsc")) or
             (sync and n.startswith("sync"))}
    return doc, files


def _book(**kw):
    return base(chapters=book.CHAPTERS, **kw)


def _protect(doc, scheme="full", keys=TITLE_KEY, subsample=None, elect=(False, False)):
    protect = {"scheme": scheme, "nonce": NONCE, "keys": keys}
    if subsample is not None:
        protect["subsample_enc_len"] = subsample
    doc["protection"]["protect"] = protect
    doc["protection"]["key_granularity"] = "chapter" if len(keys) > 1 else "title"
    doc["protection"]["elect_chunk_encryption"] = {"trsc": elect[0], "sync": elect[1]}
    return doc


def minimal():
    return base()


def chapters():
    # 24 chapters, nested three deep: a part every 4 s, two chapters in
    # each part, and sections inside the chapters. Every third start is
    # off the 20 ms grid.
    out = []
    for i in range(24):
        depth = 0 if i % 8 == 0 else (1 if i % 8 in (1, 5) else 2)
        start = 0 if i == 0 else 500 * i + (7 if i % 3 == 1 else 0)
        out.append((start, depth, "Section %d" % i))
    return base(chapters=out)


def transcript_sentence():
    doc, files = _book(transcript=True)
    raw = book.raw_chunks()
    all_files = book.all_chunk_files()
    doc["transcript"] = {"granularity": 1, "chunks": [
        {"path": "trsc-s-%d.zst" % k, "raw_len": len(raw["trsc-s-%d" % k])}
        if k in book.SPANS else None for k in range(len(book.CHAPTERS))]}
    files = {"audio.pkts": files["audio.pkts"]}
    for k in book.SPANS:
        files["trsc-s-%d.zst" % k] = all_files["trsc-s-%d.zst" % k]
    return doc, files


def transcript_word():
    return _book(transcript=True)


def sync_2ed():
    return _book(sync=True)


def protected_title_key():
    doc, files = _book(transcript=True, sync=True)
    return _protect(doc), files


# Five chapters. Chapter 2 starts at 2001 ms: just after seek entry 1's
# nominal time of 2000, and off the 20 ms grid. Entry 1's decode-start
# packet is in chapter 1, yet it serves every seek from 2000 to 3999, all
# but one millisecond of them in chapter 2. Chapter 3 starts at 4010,
# also off the grid: packet 200 straddles it and belongs to chapter 3.
KEYED_CHAPTERS = ((0, 0, "Part One"), (0, 1, "Opening"), (2001, 1, "Just after an entry"),
                  (4010, 1, "Off the grid"), (9000, 0, "Part Two"))


def protected_chapter_keys():
    doc, files = base(chapters=KEYED_CHAPTERS, transcript=True, sync=True)
    # The book's chunks, moved to this table's chapters: 1 and 2 keep
    # theirs, and the book's chapter 3 is chapter 4 here.
    t = doc["transcript"]["chunks"]
    doc["transcript"]["chunks"] = [None, t[1], t[2], None, None]
    for edition in doc["sync"]:
        c = edition["chunks"]
        edition["chunks"] = [None, c[1], c[2], None, c[3]]
    return _protect(doc, keys=chapter_keys(5), elect=(True, True)), files


def protected_subsample():
    doc, files = _book()
    return _protect(doc, scheme="subsample", subsample=16), files


def chunk_encrypted():
    doc, files = _book(transcript=True, sync=True)
    return _protect(doc, elect=(True, True)), files


def empty_span_chapter():
    # Three records share a start: two of them have empty spans (A.7).
    doc, files = base(chapters=((0, 0, "Book"), (0, 1, "Part"), (0, 2, "Chapter"),
                                (6000, 2, "Next")), transcript=True)
    t = doc["transcript"]["chunks"]
    doc["transcript"]["chunks"] = [None, None, t[1], t[2]]
    return doc, files


def large_quantum():
    doc, files = _book()
    doc["header"]["quantum_ms"] = 8000
    return doc, files


def pause_map():
    return _book(footer={"total_samples": 600973, "pause_map": {
        "min_pause_ms": 150, "entries": [[0, 160], [1980, 320], [4280, 760], [6580, 320]]}})


def cover_and_waveform():
    doc, files = _book(footer={"total_samples": 600973,
                               "waveform": {"interval": 50, "peaks": "peaks.bin"}})
    doc["cover"] = "cover.jpg"
    doc["meta"]["cover_thumb"] = "thumb.jpg"
    # Stand-ins: the container does not look inside a JPEG.
    files["cover.jpg"] = b"\xff\xd8" + bytes(range(256)) * 12 + b"\xff\xd9"
    files["thumb.jpg"] = b"\xff\xd8" + bytes(range(64)) + b"\xff\xd9"
    files["peaks.bin"] = bytes([201, 198, 187])     # ceil(12521 / 5000) = 3
    return doc, files


def exact_length():
    doc, files = _book()
    assert doc["footer"]["total_samples"] % 48 != 0
    return doc, files


def no_exact_length():
    return _book(footer={})


def chunk_over_1mib():
    doc, files = base(transcript=True)
    raw = book.raw_chunks()["trsc-big"]
    doc["transcript"] = {"granularity": 1,
                         "chunks": [{"path": "trsc-big.zst", "raw_len": len(raw)}]}
    files = {"audio.pkts": files["audio.pkts"],
             "trsc-big.zst": book.all_chunk_files()["trsc-big.zst"]}
    return _protect(doc, elect=(True, False)), files


GOLDENS = [
    ("minimal", minimal),
    ("chapters", chapters),
    ("transcript-sentence", transcript_sentence),
    ("transcript-word", transcript_word),
    ("sync-2ed", sync_2ed),
    ("protected-title-key", protected_title_key),
    ("protected-chapter-keys", protected_chapter_keys),
    ("protected-subsample", protected_subsample),
    ("chunk-encrypted", chunk_encrypted),
    ("empty-span-chapter", empty_span_chapter),
    ("large-quantum", large_quantum),
    ("pause-map", pause_map),
    ("cover-and-waveform", cover_and_waveform),
    ("exact-length", exact_length),
    ("no-exact-length", no_exact_length),
    ("chunk-over-1mib", chunk_over_1mib),
]


def get(name):
    doc, files = dict(GOLDENS)[name]()
    return Input(doc, files)


def keys_of(inp):
    """The key file for an input, or None if it is not protected."""
    p = inp.doc["protection"].get("protect")
    if not p:
        return None
    return "".join("%s %s\n" % (k["key_id"], k["key"]) for k in p["keys"])


def canonical_of(inp):
    """The same input with no protection: what unprotect must give back."""
    doc = copy.deepcopy(inp.doc)
    doc["protection"]["protect"] = None
    return Input(doc, inp.files)


def _materialize(inp, d):
    for name, data in inp.files.items():
        with open(os.path.join(d, name), "wb") as f:
            f.write(data)
    with open(os.path.join(d, "input.json"), "w") as f:
        json.dump(inp.doc, f)


def make(name, tools):
    """Build one golden with both writers and check it. Returns the file's
    bytes, its lfacinfo dump, and its key file or None."""
    inp = get(name)
    py = bytes(build(_dir(inp)))
    with tempfile.TemporaryDirectory() as d:
        _materialize(inp, d)
        out = os.path.join(d, "out.lfac")
        p = subprocess.run([os.path.join(tools, "lfacpack"), d, out], capture_output=True)
        if p.returncode != 0:
            raise SystemExit("%s: the C writer refused: %s" % (name, p.stderr.decode()))
        with open(out, "rb") as f:
            c = f.read()
        if c != py:
            raise SystemExit("%s: the two writers disagree" % name)
        cmd = [os.path.join(tools, "lfacconform"), "--json"]
        keys = keys_of(inp)
        if keys:
            kf = os.path.join(d, "keys.txt")
            with open(kf, "w") as f:
                f.write(keys)
            cmd += ["--keys", kf]
        verdict = json.loads(subprocess.run(cmd + [out], capture_output=True).stdout)
        if (verdict["verdict"] != "conforming" or verdict["not_evaluated"] or
                verdict["rules_implemented"] != 56):
            raise SystemExit("%s: lfacconform says %s: %s %s" % (
                name, verdict["verdict"], verdict["fail"], verdict["not_evaluated"]))
        dump = subprocess.run([os.path.join(tools, "lfacinfo"), "--json", "--footer",
                               "--chapters", out], capture_output=True).stdout.decode()
    return py, dump, keys


_SCRATCH = []


def _dir(inp):
    d = tempfile.TemporaryDirectory()
    _SCRATCH.append(d)
    _materialize(inp, d.name)
    return d.name


def main(argv):
    tools = os.environ.get("LFAC_TOOLS_DIR")
    if not tools or not argv or argv[0] not in ("--write", "--check"):
        sys.exit("usage: LFAC_TOOLS_DIR=<dir> python goldens.py --write [--rebase] | --check")
    write, rebase = argv[0] == "--write", "--rebase" in argv
    os.makedirs(GOLDEN_DIR, exist_ok=True)
    sums = []
    for name, _ in GOLDENS:
        data, dump, keys = make(name, tools)
        path = os.path.join(GOLDEN_DIR, name + ".lfac")
        if os.path.exists(path):
            with open(path, "rb") as f:
                same = f.read() == data
            if not same and not rebase:
                sys.exit("%s: the frozen file differs from what the writers now produce. "
                         "That is a bug or a spec change, not something to re-baseline." % name)
        elif not write:
            sys.exit("%s: not frozen yet" % name)
        if write:
            with open(path, "wb") as f:
                f.write(data)
            with open(os.path.join(GOLDEN_DIR, name + ".json"), "w") as f:
                f.write(dump)
            if keys:
                with open(os.path.join(GOLDEN_DIR, name + ".keys"), "w") as f:
                    f.write(keys)
        sums.append("%s  %s.lfac\n" % (hashlib.sha256(data).hexdigest(), name))
        print("%-24s %8d bytes  %s" % (name, len(data), sums[-1][:16]))
    if write:
        with open(os.path.join(GOLDEN_DIR, "SHA256SUMS"), "w") as f:
            f.writelines(sums)


if __name__ == "__main__":
    main(sys.argv[1:])
