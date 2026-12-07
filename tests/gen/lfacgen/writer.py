# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Lay out an LFAC file from a packaging input.

A writer computes layout, offsets, derived fields and checksums, and
nothing else (docs/packaging-input.md). It trusts packet payloads and chunk
contents: it reads each plen and each zstd frame header, and never looks
inside a payload or decompresses a chunk.
"""

import struct

import xxhash

from . import cbor, pinput, protect as protect_pass, seek
from .errors import RULE, UNREPRESENTABLE, Rejected

HEADER_LEN = 64            # A.3
FRAMING_LEN = 16           # A.4
FIRST_SECTION_OFF = 0x40   # A.3: must be 0x40 in version 1.0
CORE_BOUND = 2097152       # A.2: payload_off must not exceed 2 MiB
SAMPLES_PER_PACKET = 960   # A.10: one 20 ms frame at 48 kHz
SAMPLES_PER_MS = 48

FLAG_ENCRYPTED, FLAG_TRSC, FLAG_SYNC = 1 << 0, 1 << 1, 1 << 3   # A.3
SFLAG_CHUNKS_ENCRYPTED = 1 << 1                                 # A.4


def xxh64(data):
    # Seed 0 for every xxHash64 in the format (A.1).
    return xxhash.xxh64_intdigest(data, seed=0)


def pad8(n):
    return -n % 8


class Layout:
    """Where things landed. The protection pass works from this, so it
    never has to parse the file it is modifying."""

    def __init__(self):
        self.sections = []        # (tag, offset, framed_len), before FOOT
        self.footer_off = 0
        self.rec02_off = 0        # offset of record 0x02's 6-byte header
        self.end_off = 0          # offset of the end record's 6-byte header
        self.prot_body_off = 0
        self.audi_body_off = 0
        self.record_offsets = []  # per record, relative to AUDI's body
        self.plens = []
        self.chunks = []          # (domain, chapter, chunk_off, comp_len)


def build(directory, enforce_core_bound=True):
    """Return the bytes of the file a packaging input describes.

    Raises Rejected for an input a writer must refuse.

    enforce_core_bound exists for one invalid fixture: a file whose
    navigation core really is over 2 MiB cannot be made by patching bytes,
    and a writer refuses to produce it. Nothing else may turn it off.
    """
    pin = pinput.load(directory)
    buf, layout = _canonical(pin, enforce_core_bound)
    if pin["protection"]["protect"] is not None:
        protect_pass.apply(buf, layout, pin)
    return bytes(buf)


def _walk_packets(packets):
    """AUDI-RECORDS-TILE and AUDI-PLEN-NONZERO (A.10). Returns the offset
    and plen of every record."""
    offsets, plens = [], []
    o, end = 0, len(packets)
    while o < end:
        if o + 2 > end:
            raise Rejected(RULE, "audio.packets does not tile (AUDI-RECORDS-TILE)")
        plen = packets[o] | (packets[o + 1] << 8)
        if plen == 0:
            raise Rejected(RULE, "audio.packets holds a record with plen 0 "
                                 "(AUDI-PLEN-NONZERO)")
        if o + 2 + plen > end:
            raise Rejected(RULE, "audio.packets does not tile (AUDI-RECORDS-TILE)")
        offsets.append(o)
        plens.append(plen)
        o += 2 + plen
    return offsets, plens


def _check_program(pin, n):
    """The class 3 checks that need the record count N."""
    h = pin["header"]
    duration_ms = h["duration_ms"]

    # HDR-DURATION-RECORDS (A.10).
    if not (n - 1) * 20 < duration_ms <= n * 20:
        raise Rejected(RULE, "duration_ms does not fit %d records (HDR-DURATION-RECORDS)" % n)

    # CHAP-RECORDS-VALID (A.7).
    chapters = pin["chapters"]
    if chapters[0]["start_ms"] != 0:
        raise Rejected(RULE, "chapter 0 does not start at 0 (CHAP-RECORDS-VALID)")
    last_start_at_depth = {}
    depths_seen = set()
    previous = 0
    for i, c in enumerate(chapters):
        start, depth = c["start_ms"], c["depth"]
        if start >= duration_ms:
            raise Rejected(RULE, "chapter %d starts at or after duration_ms "
                                 "(CHAP-RECORDS-VALID)" % i)
        if start < previous:
            raise Rejected(RULE, "chapter %d is out of order (CHAP-RECORDS-VALID)" % i)
        # Starts are non-decreasing, so an equal start at the same depth can
        # only be the most recent record of that depth.
        if last_start_at_depth.get(depth) == start:
            raise Rejected(RULE, "chapter %d repeats a start at its depth "
                                 "(CHAP-RECORDS-VALID)" % i)
        if depth > 0 and depth - 1 not in depths_seen:
            raise Rejected(RULE, "chapter %d has no earlier record one level up "
                                 "(CHAP-RECORDS-VALID)" % i)
        last_start_at_depth[depth] = start
        depths_seen.add(depth)
        previous = start

    f = pin["footer"]
    ts = f["total_samples"]
    if ts is not None:
        # FOOT-SAMPLES-RANGE and FOOT-SAMPLES-DURATION (A.13).
        if not (n - 1) * SAMPLES_PER_PACKET < ts <= n * SAMPLES_PER_PACKET:
            raise Rejected(RULE, "total_samples does not fit %d records "
                                 "(FOOT-SAMPLES-RANGE)" % n)
        if ts < h["pre_skip"]:
            raise Rejected(RULE, "total_samples is below pre_skip (FOOT-SAMPLES-RANGE)")
        if duration_ms != -(-ts // SAMPLES_PER_MS):
            raise Rejected(RULE, "duration_ms is not the ceiling of total_samples / 48 "
                                 "(FOOT-SAMPLES-DURATION)")

    w = f["waveform"]
    if w is not None:
        # FOOT-WAVEFORM-COUNT (A.13). interval is in tenths of a second.
        if w["interval"] < 1:
            raise Rejected(RULE, "waveform interval is 0 (FOOT-WAVEFORM-COUNT)")
        count = -(-duration_ms // (w["interval"] * 100))
        if len(w["peaks"]) != count:
            raise Rejected(RULE, "waveform has %d peaks, needs %d (FOOT-WAVEFORM-COUNT)"
                           % (len(w["peaks"]), count))

    p = f["pause_map"]
    if p is not None:
        # FOOT-PAUSEMAP-ORDER (A.13).
        end_of_previous = 0
        for start, dur in p["entries"]:
            if start < end_of_previous:
                raise Rejected(RULE, "pause map is unsorted or overlapping "
                                     "(FOOT-PAUSEMAP-ORDER)")
            if start + dur > duration_ms:
                raise Rejected(RULE, "pause map entry runs past duration_ms "
                                     "(FOOT-PAUSEMAP-ORDER)")
            if dur < p["min_pause_ms"]:
                raise Rejected(RULE, "pause map entry is shorter than min_pause_ms "
                                     "(FOOT-PAUSEMAP-ORDER)")
            end_of_previous = start + dur


def _meta_body(pin):
    m = pin["meta"]
    pairs = []
    for key in ("title", "subtitle", "publisher", "language", "pubdate", "description"):
        if key in m:
            pairs.append((cbor.tstr(key), cbor.tstr(m[key])))
    for key in ("authors", "narrators"):
        if key in m:
            pairs.append((cbor.tstr(key), cbor.array(cbor.tstr(s) for s in m[key])))
    if "ids" in m:
        pairs.append((cbor.tstr("ids"), cbor.map_((cbor.tstr(k), cbor.tstr(v))
                                                  for k, v in m["ids"].items())))
    if "series" in m:
        pairs.append((cbor.tstr("series"), cbor.map_([
            (cbor.tstr("name"), cbor.tstr(m["series"]["name"])),
            (cbor.tstr("index"), cbor.float64(m["series"]["index"]))])))
    for key in ("loudness", "speed_hint"):
        if key in m:
            pairs.append((cbor.tstr(key), cbor.map_((cbor.tstr(k), cbor.float64(v))
                                                    for k, v in m[key].items())))
    if "cover_thumb" in m:
        pairs.append((cbor.tstr("cover_thumb"), cbor.bstr(m["cover_thumb"])))
    if pin["cover"] is not None:
        # cover_ref is derived, never given. hash is xxHash64 in canonical
        # big-endian form, because it is a byte string and not an integer
        # field (A.1).
        pairs.append((cbor.tstr("cover_ref"), cbor.map_([
            (cbor.tstr("len"), cbor.uint(len(pin["cover"]))),
            (cbor.tstr("hash"), cbor.bstr(xxh64(pin["cover"]).to_bytes(8, "big")))])))
    for key, encoded_value in m["extra"]:
        # An unknown key's value is copied verbatim and sorted into place.
        pairs.append((cbor.tstr(key), encoded_value))
    body = cbor.map_(pairs)
    if len(body) > pinput.META_BODY_CAP:
        raise Rejected(RULE, "META body exceeds 262 144 bytes (META-BODY-CAP)")
    return body


def _prot_body(pin):
    # Written for the unprotected canonical: scheme 0x00 and zeroed key
    # fields. key_granularity and key_count still declare the slot shape, so
    # the section has the size its protected counterpart needs (A.6).
    prot = pin["protection"]
    return (struct.pack("<BBHHH", 0, 1 if prot["per_chapter"] else 0, 0,
                        prot["key_count"], 0)
            + bytes(16 * prot["key_count"]))


def _chap_body(pin, quantum_ms):
    out = bytearray(struct.pack("<I", len(pin["chapters"])))
    for c in pin["chapters"]:
        # seek_entry is derived: the entry covering the chapter start (A.7).
        seek_entry = c["start_ms"] // quantum_ms
        out += struct.pack("<QIBBH", c["start_ms"], seek_entry, c["depth"], 0,
                           len(c["title"]))
        out += c["title"]
    return bytes(out)


def _descriptor(placed):
    # chunk_off u64 (absolute), comp_len u32, raw_len u32. All zero for a
    # chapter with no chunk (A.8).
    if placed is None:
        return bytes(16)
    return struct.pack("<QII", placed[0], placed[1], placed[2])


def _trsc_body(pin, placed):
    t = pin["transcript"]
    out = bytearray(struct.pack("<IB3x", len(pin["chapters"]), t["granularity"]))
    for k in range(len(pin["chapters"])):
        out += _descriptor(placed.get((0, k)))
    return bytes(out)


def _sync_body(pin, placed):
    out = bytearray(struct.pack("<H6x", len(pin["sync"])))
    for e, edition in enumerate(pin["sync"]):
        # Packed with no alignment padding (A.9).
        out += struct.pack("<BBH", edition["locator_scheme"], edition["anchor_granularity"],
                           len(edition["edition_id"]))
        out += edition["content_hash"]
        out += edition["edition_id"]
        out += struct.pack("<I", len(pin["chapters"]))
        for k in range(len(pin["chapters"])):
            out += _descriptor(placed.get((1 + e, k)))
    return bytes(out)


def _trsc_len(pin):
    return 8 + 16 * len(pin["chapters"])


def _sync_len(pin):
    return 8 + sum(40 + len(e["edition_id"]) + 16 * len(pin["chapters"])
                   for e in pin["sync"])


def _chunk_order(pin):
    """Yield (domain, chapter, chunk) in A.12's order: ascending chapter,
    and within a chapter the transcript chunk, then sync chunks in edition
    order. domain is A.8's keystream domain: 0 for TRSC, 1 + e for edition
    e."""
    for k in range(len(pin["chapters"])):
        if pin["transcript"] is not None and pin["transcript"]["chunks"][k] is not None:
            yield 0, k, pin["transcript"]["chunks"][k]
        for e, edition in enumerate(pin["sync"]):
            if edition["chunks"][k] is not None:
                yield 1 + e, k, edition["chunks"][k]


def _cdat_body(pin, body_off):
    """Chunks tile the body: each starts on an 8-byte boundary, padding
    between them is zero, and the body ends where the last chunk ends
    (A.12). Returns the body and where each chunk was placed."""
    out = bytearray()
    placed = {}
    for domain, k, chunk in _chunk_order(pin):
        out += bytes(pad8(body_off + len(out)))
        placed[(domain, k)] = (body_off + len(out), len(chunk["data"]), chunk["raw_len"])
        out += chunk["data"]
    return bytes(out), placed


def _record(rtag, body):
    # rtag u8, reserved u8, rlen u32 (A.13).
    return struct.pack("<BBI", rtag, 0, len(body)) + body


def _canonical(pin, enforce_core_bound=True):
    """Build the unprotected canonical file."""
    h = pin["header"]
    packets = pin["packets"]
    record_offsets, plens = _walk_packets(packets)
    n = len(record_offsets)
    _check_program(pin, n)

    duration_ms, quantum_ms = h["duration_ms"], h["quantum_ms"]
    if seek.entry_count(duration_ms, quantum_ms) > pinput.U32:
        raise Rejected(UNREPRESENTABLE, "entry_count does not fit a u32")

    has_trsc = pin["transcript"] is not None
    has_sync = bool(pin["sync"])
    has_cdat = has_trsc or has_sync   # A.2: CDAT iff TRSC or SYNC

    chapter_starts = [c["start_ms"] for c in pin["chapters"]]
    bodies = [
        (b"META", 0, _meta_body(pin)),
        (b"PROT", 0, _prot_body(pin)),
        (b"CHAP", 0, _chap_body(pin, quantum_ms)),
    ]
    # TRSC and SYNC hold absolute chunk offsets, which depend on where CDAT
    # lands, which depends on their own sizes. Their sizes do not depend on
    # the offsets, so reserve them now and fill them once CDAT is placed.
    if has_trsc:
        bodies.append((b"TRSC", SFLAG_CHUNKS_ENCRYPTED if pin["protection"]["elect_trsc"]
                       else 0, bytes(_trsc_len(pin))))
    if has_sync:
        bodies.append((b"SYNC", SFLAG_CHUNKS_ENCRYPTED if pin["protection"]["elect_sync"]
                       else 0, bytes(_sync_len(pin))))
    bodies.append((b"SEEK", 0, seek.body(duration_ms, quantum_ms, chapter_starts,
                                         record_offsets)))
    bodies.append((b"AUDI", 0, packets))

    def offsets_of(section_bodies):
        off, table = FIRST_SECTION_OFF, {}
        for tag, _, body in section_bodies:
            table[tag] = off
            off += FRAMING_LEN + len(body) + pad8(len(body))
        return table, off

    table, next_off = offsets_of(bodies)
    placed = {}
    if has_cdat:
        cdat, placed = _cdat_body(pin, next_off + FRAMING_LEN)
        bodies.append((b"CDAT", 0, cdat))
        bodies = [(tag, sflags,
                   _trsc_body(pin, placed) if tag == b"TRSC" else
                   _sync_body(pin, placed) if tag == b"SYNC" else body)
                  for tag, sflags, body in bodies]
        table, next_off = offsets_of(bodies)
    footer_off = next_off

    # HDR-CORE-BOUND (A.2). Raising quantum_ms to fit is lfacenc's job. A
    # writer refuses.
    if enforce_core_bound and table[b"AUDI"] > CORE_BOUND:
        raise Rejected(RULE, "navigation core exceeds 2 MiB (HDR-CORE-BOUND)")

    layout = Layout()
    buf = bytearray(HEADER_LEN)
    for tag, sflags, body in bodies:
        off = len(buf)
        assert off == table[tag] and off % 8 == 0
        buf += struct.pack("<4sIQ", tag, sflags, len(body)) + body + bytes(pad8(len(body)))
        layout.sections.append((tag, off, len(buf) - off))
    assert len(buf) == footer_off

    flags = (FLAG_TRSC if has_trsc else 0) | (FLAG_SYNC if has_sync else 0)
    struct.pack_into("<4sBBHBBHQQQQQ8s", buf, 0, b"LFAC", 1, 0, flags, 0x01,
                     h["channels"], h["pre_skip"], duration_ms, table[b"SEEK"],
                     table[b"AUDI"], footer_off, FIRST_SECTION_OFF, bytes(8))
    _write_header_crc(buf)

    layout.footer_off = footer_off
    layout.prot_body_off = table[b"PROT"] + FRAMING_LEN
    layout.audi_body_off = table[b"AUDI"] + FRAMING_LEN
    layout.record_offsets, layout.plens = record_offsets, plens
    layout.chunks = [(domain, k) + placed[(domain, k)][:2] for domain, k in sorted(
        placed, key=lambda dk: placed[dk][0])]

    _append_footer(buf, layout, pin)
    return buf, layout


def _write_header_crc(buf):
    import zlib
    # CRC-32/ISO-HDLC over bytes 0x00-0x3B, stored little-endian (A.1, A.3).
    # zlib.crc32 is that variant.
    struct.pack_into("<I", buf, 0x3C, zlib.crc32(bytes(buf[:0x3C])))


def checksum_record_body(buf, layout):
    """Record 0x02: the whole-file hash over bytes 0 to footer_off - 1, then
    one hash per section over its framed extent (A.13)."""
    out = bytearray(struct.pack("<QH", xxh64(bytes(buf[:layout.footer_off])),
                                len(layout.sections)))
    for tag, off, framed_len in layout.sections:
        out += struct.pack("<4sQ", tag, xxh64(bytes(buf[off:off + framed_len])))
    return bytes(out)


def footer_hash(buf, layout):
    """xxHash64 from FOOT's framing up to the first byte of the end record
    (A.13)."""
    return xxh64(bytes(buf[layout.footer_off:layout.end_off]))


def _append_footer(buf, layout, pin):
    f = pin["footer"]
    footer_off = layout.footer_off

    # Records in ascending rtag order, end record last (A.13).
    rec01 = bytearray(struct.pack("<H", len(layout.sections)))
    for tag, off, framed_len in layout.sections:
        rec01 += struct.pack("<4sQQ", tag, off, framed_len)
    records = [(0x01, bytes(rec01)), (0x02, checksum_record_body(buf, layout))]
    if f["waveform"] is not None:
        w = f["waveform"]
        records.append((0x03, struct.pack("<HI", w["interval"], len(w["peaks"])) + w["peaks"]))
    if pin["cover"] is not None:
        records.append((0x04, pin["cover"]))
    if f["total_samples"] is not None:
        records.append((0x05, struct.pack("<Q", f["total_samples"])))
    if f["pause_map"] is not None:
        p = f["pause_map"]
        body = bytearray(struct.pack("<HHI", p["min_pause_ms"], 0, len(p["entries"])))
        for start, dur in p["entries"]:
            body += struct.pack("<II", start, dur)
        records.append((0x06, bytes(body)))

    for rtag, body in records:
        if len(body) > pinput.U32:
            raise Rejected(UNREPRESENTABLE, "footer record 0x%02x does not fit rlen" % rtag)

    encoded = bytearray()
    rec02_rel = None
    for rtag, body in records:
        if rtag == 0x02:
            rec02_rel = len(encoded)
        encoded += _record(rtag, body)
    end_rel = len(encoded)
    body_len = end_rel + 6 + 24   # the end record: 6-byte header, rlen 24

    buf += struct.pack("<4sIQ", b"FOOT", 0, body_len)
    body_off = footer_off + FRAMING_LEN
    buf += encoded
    layout.rec02_off = body_off + rec02_rel
    layout.end_off = body_off + end_rel

    # The end record is the final bytes of the file, with no padding after
    # it, so the trailer sits at EOF-24 (A.13). Its hash is computed last,
    # after every other record is final.
    buf += _record(0x00, b"LFACEND." + struct.pack("<QQ", footer_off,
                                                   footer_hash(buf, layout)))
