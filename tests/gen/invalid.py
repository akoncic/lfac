# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The invalid-file corpus.

One list of every invalid file the tests use, each with the rules
that must fail. The rules that must come back "not evaluated" are never
listed: they follow from A.15's Needs column, which lfacgen/rules.py holds
a copy of, and from three facts read off the file itself.

    python invalid.py --write <dir>   write the files and expected.json
    python invalid.py --list          names and fail sets

The files are not committed. They are built from the same checked-in and
generated inputs the tests use, so the list here is the corpus.
"""

import json
import os
import struct
import sys

from lfacgen import rules
from lfacgen.raw import Raw

ALL = frozenset(rules.NEEDS)
# Advisory: it reports and never fails, so no file can break it (A.15).
CANNOT_FAIL = frozenset(["AUDI-CHAPTER-INDEPENDENT"])


def facts(data):
    """What the not-evaluated set depends on besides the fail set: whether
    the file has SYNC, whether it claims to be protected, and whether any
    chunk is ciphertext (A.8: both conditions)."""
    try:
        r = Raw(data)
    except Exception:
        # A header-level fixture that cannot be taken apart again.
        return {"has_sync": False, "encrypted": False, "ciphertext_chunks": False}
    encrypted = bool(r.header["flags"] & 1)
    elected = False
    for s in r.sections:
        if s.tag in (b"TRSC", b"SYNC") and s.sflags & 2:
            # Elected, and there is at least one chunk to be ciphertext.
            body = s.body
            if s.tag == b"TRSC":
                elected |= any(body[8:])
            else:
                o = 8
                for _ in range(struct.unpack_from("<H", body, 0)[0] if len(body) >= 2 else 0):
                    if o + 36 > len(body):
                        break
                    o += 36 + struct.unpack_from("<H", body, o + 2)[0]
                    if o + 4 > len(body):
                        break
                    n = struct.unpack_from("<I", body, o)[0]
                    elected |= any(body[o + 4:o + 4 + 16 * n])
                    o += 4 + 16 * n
    return {"has_sync": any(s.tag == b"SYNC" for s in r.sections), "encrypted": encrypted,
            "ciphertext_chunks": encrypted and elected}


def expected_not_evaluated(data, must_fail, has_sync=None):
    f = facts(data)
    # A rule that failed was evaluated, whatever else would have held it
    # back: a file may have some chunks that fail and others that are
    # ciphertext.
    return rules.not_evaluated(must_fail, ALL,
                               has_sync=f["has_sync"] if has_sync is None else has_sync,
                               encrypted_without_keys=f["encrypted"],
                               ciphertext_chunks=f["ciphertext_chunks"]) - set(must_fail)


def corpus():
    """Yield (name, bytes, rules that must fail, has_sync override)."""
    import book
    import goldens
    import test_reader
    import test_writer
    import test_chapters_seek
    import test_decoder
    import test_text

    bases = test_reader.Bases().data
    for name, base, mutate, options, must_fail in test_reader.INVALID:
        yield "container-" + name, test_reader.build_invalid(bases[base], mutate, options), must_fail, \
            base == "rich"

    meta_bases = {"plain": test_writer.plain().build(), "rich": test_reader.rich_input().build()}
    for name, base, mutate, must_fail in test_writer.INVALID_META:
        r = Raw(meta_bases[base])
        mutate(r)
        yield "meta-" + name, r.assemble(), must_fail, base == "rich"

    nav_base = test_chapters_seek.program(300, 6000, 2000, [(0, 0, "One"), (2000, 0, "Two"),
                                                 (4000, 0, "Three")]).build()
    for name, mutate, must_fail in test_chapters_seek.INVALID_NAV:
        r = Raw(nav_base)
        mutate(r)
        yield "nav-" + name, r.assemble(), must_fail, None

    audio_base = test_decoder.speech().build()
    for name, payload in test_decoder.BAD_PACKETS:
        r = Raw(audio_base)
        test_decoder._first_payload(payload)(r)
        yield "audio-" + name, r.assemble(), ["AUDI-FRAME-DURATION"], None

    text_base = bytes(test_text.book_input().build())
    for name, mutate, must_fail in test_text.INVALID:
        e = test_text.ChunkEdit(text_base)
        if name == "window-over-8-mib":
            data = test_text._replace(b"TRSC", test_text.window_25_frame(), len(test_text.BIG))(e)
        else:
            data = mutate(e)
        yield "text-" + name, data, must_fail, None

    # The conjunction, both ways round.
    r = Raw(bytes(goldens.get("chunk-encrypted").build()))
    r.section(b"TRSC").sflags = 0
    yield ("prot-ciphertext-declared-clear", r.assemble(),
           ["CHUNK-ENC-CONJUNCTION", "CHUNK-ZSTD-FRAME"], None)
    r = Raw(bytes(goldens.get("protected-title-key").build()))
    r.section(b"TRSC").sflags = 2
    yield "prot-cleartext-declared-encrypted", r.assemble(), ["CHUNK-ENC-CONJUNCTION"], None
    del book


# The cases every conformance checker should be shown: each row's
# description, and the corpus file that is that case. A row with None has
# no file, and the comment beside it says why.
REQUIRED_CASES = [
    ("wrong magic", "container-wrong-magic"),
    ("version_major 2", "container-version-major-2"),
    ("a file truncated mid-section", None),          # built by test_reader's truncation test
    ("a body_len running past the end of the file", "container-body-len-past-eof"),
    ("bad CRC", "container-bad-crc"),
    ("codec_id 0x02", "container-codec-id-2"),
    ("channels 3", "container-channels-3"),
    ("payload_off pointing 16 bytes late", "container-payload-off-16-late"),
    ("bit 2 set", "container-flag-bit-2"),
    ("flag bit 1 set with no TRSC", "container-flag-trsc-without-trsc"),
    ("pre_skip 312", "container-pre-skip-312"),
    ("duration_ms one packet too long", "container-duration-one-packet-long"),
    ("payload_off past 2 MiB", "container-core-over-2-mib"),
    ("SEEK before CHAP", "container-seek-before-chap"),
    ("two META sections", "container-two-meta"),
    ("a section starting off the 8-byte boundary", None),   # cannot be built: every writer here aligns sections
    ("non-zero padding", "container-non-zero-padding"),
    ("sflags bit 0 set on META", "container-sflags-bit0-on-meta"),
    ("a non-zero reserved byte in CHAP", "nav-chap-reserved-byte"),
    ("a META body cut off mid-item", "meta-meta-cut-mid-item"),
    ("oversized META", "meta-meta-oversized-body"),
    ("non-deterministic META encoding", "meta-meta-keys-out-of-order"),
    ("cover_ref.hash not matching record 0x04", "meta-cover-ref-hash"),
    ("scheme 0x03", "meta-prot-scheme-3"),
    ("subsample_enc_len 8 under scheme 0x02", "meta-prot-subsample-8"),
    ("key_count mismatch", "meta-prot-one-key-per-chapter"),
    ("scheme/flag inconsistency", "meta-prot-scheme-without-flag"),
    ("sflags bit 1 set on CHAP", "container-sflags-bit1-on-chap"),
    ("record 0 with start_ms 5", "nav-chap-record-0-at-5"),
    ("chapters out of order", "nav-chap-out-of-order"),
    ("a last chapter whose start_ms equals duration_ms", "nav-chap-last-at-duration"),
    ("a seek_entry off by one", "nav-chap-seek-entry-off-by-one"),
    ("plen 0", "container-plen-zero"),
    ("a 60 ms single-frame packet", "audio-a-60-ms-frame"),
    ("AUDI records that do not tile", "container-audi-does-not-tile"),
    ("quantum_ms of 0", "nav-seek-quantum-0"),
    ("quantum_ms of 30", "nav-seek-quantum-30"),
    ("entry_count one short", "nav-seek-entry-count-one-short"),
    ("final entry with pre_roll 4", "nav-seek-final-entry-pre-roll-4"),
    ("an entry not clamped at a chapter boundary", "nav-seek-entry-not-clamped-at-a-chapter"),
    ("every pkt_off 16 too large", "nav-seek-every-pkt-off-16-late"),
    ("a pkt_off past the end of AUDI", "nav-seek-pkt-off-past-the-end"),
    ("TRSC.chapter_count not matching CHAP", "text-trsc-chapter-count"),
    ("SYNC descriptors that leave a residue", "container-sync-residue"),
    ("anchor_granularity 0x03", "container-sync-anchor-granularity-3"),
    ("edition_count of 128", "container-sync-128-editions"),
    ("chunk offset outside CDAT", "text-chunk-runs-past-cdat"),
    ("two overlapping chunks", "text-chunks-overlap"),
    ("64 unaddressed bytes between two chunks", "text-chunk-gap"),
    ("comp_len over 256 MiB", "text-comp-len-over-256-mib"),
    ("chapter 2's chunks placed before chapter 1's", "text-chunks-out-of-order"),
    ("cleartext chunks in a file with both encryption conditions set",
     "prot-cleartext-declared-encrypted"),
    ("a chunk made of two frames", "text-two-frames"),
    ("a frame with a 16 MiB window", "text-window-over-8-mib"),
    ("a span stream that stops mid-record", "text-stream-ends-inside-a-span"),
    ("an anchor with both flags", "text-anchor-both-flags"),
    ("a TEXT_ONLY anchor with a non-zero delta", "text-text-only-with-a-delta"),
    ("padded varint in a chunk", "text-varint-padded"),
    ("a footer that does not tile", "container-footer-does-not-tile"),
    ("a footer with a repeated rtag", "container-footer-repeated-rtag"),
    ("end record offset field not equal to footer_off", "container-end-record-offset"),
    ("footer-hash-mismatch", "container-footer-hash-mismatch"),
    ("record 0x05 placed before record 0x02", "container-record-05-before-02"),
    ("record 0x01 missing a section", "container-table-missing-a-section"),
    ("a stale whole-file hash", "container-stale-whole-file-hash"),
    ("a stale AUDI section hash", "container-stale-audi-hash"),
    ("total_samples beyond N x 960", "container-total-samples-beyond-n"),
    ("duration_ms not the ceiling of total_samples / 48", "container-duration-not-the-ceiling"),
    ("overlapping pause-map entries", "container-overlapping-pauses"),
    ("waveform count one short", "container-waveform-count-short"),
    ("record 0x06 whose rlen disagrees with its count", "container-record-06-rlen-vs-count"),
    ("a chapter title with invalid UTF-8", "nav-chap-title-invalid-utf8"),
    ("a CBOR tag in META", "meta-meta-tag"),
    ("title encoded as an integer", "meta-meta-title-as-integer"),
]


def main(argv):
    if argv[:1] == ["--list"]:
        for name, data, must_fail, _ in corpus():
            print("%-48s %8d  %s" % (name, len(data), ", ".join(must_fail)))
        return
    if len(argv) != 2 or argv[0] != "--write":
        sys.exit("usage: python invalid.py --write <dir> | --list")
    os.makedirs(argv[1], exist_ok=True)
    expected = {}
    for name, data, must_fail, has_sync in corpus():
        with open(os.path.join(argv[1], name + ".lfac"), "wb") as f:
            f.write(data)
        expected[name] = {"fail": sorted(must_fail),
                          "not_evaluated": sorted(expected_not_evaluated(data, must_fail,
                                                                         has_sync))}
    with open(os.path.join(argv[1], "expected.json"), "w") as f:
        json.dump(expected, f, indent=1, sort_keys=True)
    print("%d files" % len(expected))


if __name__ == "__main__":
    main(sys.argv[1:])
