# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Lower-level layout for invalid and reader-only fixtures.

A file that must fail a rule cannot come out of the writer, which refuses
to produce one (docs/packaging-input.md). This module takes a valid file
apart into its header fields, sections and footer records, lets a test
change any of them, and puts the pieces back together. What gets repaired
on the way back (offsets, tables, hashes, CRC) is the caller's choice, so
a fixture can break exactly one thing and keep everything else consistent.
"""

import struct
import zlib

import xxhash

HEADER_FMT = "<4sBBHBBHQQQQQ8sI"
HEADER_FIELDS = ("magic", "major", "minor", "flags", "codec_id", "channels", "pre_skip",
                 "duration_ms", "seek_index_off", "payload_off", "footer_off",
                 "first_section_off", "enc_nonce", "crc32")


def xxh(data):
    return xxhash.xxh64_intdigest(bytes(data), seed=0)


class Section:
    def __init__(self, tag, sflags, body, pad=None):
        self.tag, self.sflags, self.body = tag, sflags, bytes(body)
        self.pad = pad                # None: zero bytes to the 8-byte boundary
        self.body_len = None          # None: len(body). Set to lie in the framing


class Record:
    def __init__(self, rtag, body, reserved=0):
        self.rtag, self.body, self.reserved = rtag, bytes(body), reserved
        self.rlen = None              # None: len(body). Set to lie in the header
        # Records 0x01 and 0x02 are rebuilt from the layout unless a test
        # takes one over by clearing this.
        self.auto = rtag in (0x01, 0x02)


class Raw:
    def __init__(self, data):
        self.header = dict(zip(HEADER_FIELDS, struct.unpack_from(HEADER_FMT, data, 0)))
        self.sections = []
        off = self.header["first_section_off"]
        while True:
            tag, sflags, body_len = struct.unpack_from("<4sIQ", data, off)
            body = data[off + 16:off + 16 + body_len]
            if tag == b"FOOT":
                self.foot_sflags = sflags
                break
            self.sections.append(Section(tag, sflags, body))
            off += 16 + body_len + (-body_len % 8)
        # Where CDAT's body sat in the file this was parsed from. Chunk
        # descriptors hold absolute offsets, so they are stale as soon as
        # anything ahead of CDAT changes size.
        self.cdat_body_was = None
        at = self.header["first_section_off"]
        for sec in self.sections:
            if sec.tag == b"CDAT":
                self.cdat_body_was = at + 16
            at += 16 + len(sec.body) + (-len(sec.body) % 8)
        self.records = []
        o = 0
        while True:
            rtag, reserved, rlen = struct.unpack_from("<BBI", body, o)
            if rtag == 0x00:
                break
            self.records.append(Record(rtag, body[o + 6:o + 6 + rlen], reserved))
            o += 6 + rlen
        # Set any of these to break the end record on purpose.
        self.end_trailer = b"LFACEND."
        self.end_offset_delta = 0
        self.end_hash_xor = 0

    def section(self, tag):
        return next(s for s in self.sections if s.tag == tag)

    def record(self, rtag):
        return next(r for r in self.records if r.rtag == rtag)

    def _move_chunk_offsets(self, delta):
        """Add delta to every non-zero chunk_off in TRSC and SYNC. A body
        a test has reshaped is left alone wherever it stops making sense."""
        def moved(body, at, count):
            body = bytearray(body)
            for k in range(count):
                o = at + 16 * k
                if o + 16 > len(body):
                    break
                if any(body[o:o + 16]):
                    off = struct.unpack_from("<Q", body, o)[0]
                    struct.pack_into("<Q", body, o, (off + delta) % (1 << 64))
            return body

        for sec in self.sections:
            if sec.tag == b"TRSC" and len(sec.body) >= 8:
                sec.body = bytes(moved(sec.body, 8, (len(sec.body) - 8) // 16))
            elif sec.tag == b"SYNC" and len(sec.body) >= 8:
                body, o = bytearray(sec.body), 8
                for _ in range(struct.unpack_from("<H", body, 0)[0]):
                    if o + 36 > len(body):
                        break
                    o += 36 + struct.unpack_from("<H", body, o + 2)[0]
                    if o + 4 > len(body):
                        break
                    count = struct.unpack_from("<I", body, o)[0]
                    o += 4
                    if o + 16 * count > len(body):
                        break
                    body = moved(body, o, count)
                    o += 16 * count
                sec.body = bytes(body)

    def assemble(self, fix_offsets=True, fix_crc=True, fix_chunk_offsets=True):
        """Lay the pieces out again.

        Offsets in the header, chunk offsets in TRSC and SYNC, FOOT records
        0x01 and 0x02 (unless taken over), the footer hash and the header
        CRC are recomputed from what
        is actually written, so a change to one section does not leave a
        stale checksum somewhere else by accident.
        """
        if fix_chunk_offsets and self.cdat_body_was is not None:
            at = 64
            for sec in self.sections:
                if sec.tag == b"CDAT":
                    self._move_chunk_offsets(at + 16 - self.cdat_body_was)
                    self.cdat_body_was = at + 16
                    break
                at += 16 + len(sec.body) + (len(sec.pad) if sec.pad is not None
                                            else -len(sec.body) % 8)
        h = dict(self.header)
        out = bytearray(64)
        placed = []                   # (tag, offset, framed_len)
        for s in self.sections:
            off = len(out)
            pad = bytes(-len(s.body) % 8) if s.pad is None else s.pad
            body_len = len(s.body) if s.body_len is None else s.body_len
            out += struct.pack("<4sIQ", s.tag, s.sflags, body_len) + s.body + pad
            placed.append((s.tag, off, len(out) - off))
        footer_off = len(out)

        if fix_offsets:
            first = lambda tag: next((o for t, o, _ in placed if t == tag), 0)
            h["seek_index_off"], h["payload_off"] = first(b"SEEK"), first(b"AUDI")
            h["footer_off"] = footer_off
        struct.pack_into(HEADER_FMT, out, 0, *[h[k] for k in HEADER_FIELDS])
        if fix_crc:
            struct.pack_into("<I", out, 0x3C, zlib.crc32(bytes(out[:0x3C])))

        for r in self.records:
            if not r.auto:
                continue
            if r.rtag == 0x01:
                r.body = struct.pack("<H", len(placed)) + b"".join(
                    struct.pack("<4sQQ", t, o, n) for t, o, n in placed)
            else:
                r.body = struct.pack("<QH", xxh(out[:footer_off]), len(placed)) + b"".join(
                    struct.pack("<4sQ", t, xxh(out[o:o + n])) for t, o, n in placed)

        encoded = b"".join(
            struct.pack("<BBI", r.rtag, r.reserved, len(r.body) if r.rlen is None else r.rlen)
            + r.body for r in self.records)
        out += struct.pack("<4sIQ", b"FOOT", self.foot_sflags, len(encoded) + 30)
        out += encoded
        footer_hash = xxh(out[footer_off:]) ^ self.end_hash_xor
        out += struct.pack("<BBI", 0x00, 0, 24) + self.end_trailer + struct.pack(
            "<QQ", footer_off + self.end_offset_delta, footer_hash)
        return bytes(out)
