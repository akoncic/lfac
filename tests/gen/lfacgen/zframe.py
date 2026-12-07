# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Read a zstd frame's header and extent without decompressing (RFC 8878).

A writer checks every CHUNK-ZSTD-FRAME condition from the frame header and
the block headers, and never decompresses a chunk
(docs/packaging-input.md). This parser is hand-written so that the check
does not lean on the same libzstd the C side uses.
"""

MAGIC = bytes.fromhex("28b52ffd")  # 0xFD2FB528, little-endian on disk (A.15)


class BadFrame(ValueError):
    pass


class FrameInfo:
    def __init__(self, content_size, window_size, has_dict_id, frame_len):
        self.content_size = content_size  # None when the header omits it
        self.window_size = window_size
        self.has_dict_id = has_dict_id
        self.frame_len = frame_len        # bytes from the magic to the frame's end


def inspect(data):
    """Parse the first frame in data. Raise BadFrame if it is not one."""
    if data[:4] != MAGIC:
        raise BadFrame("no zstd frame magic")
    pos = 4
    if pos >= len(data):
        raise BadFrame("truncated frame header")
    fhd = data[pos]
    pos += 1

    fcs_flag = fhd >> 6
    single_segment = bool(fhd & 0x20)
    if fhd & 0x08:
        raise BadFrame("reserved frame header bit set")
    has_checksum = bool(fhd & 0x04)
    dict_flag = fhd & 0x03

    window_descriptor = None
    if not single_segment:
        if pos >= len(data):
            raise BadFrame("truncated frame header")
        window_descriptor = data[pos]
        pos += 1

    dict_size = (0, 1, 2, 4)[dict_flag]
    pos += dict_size

    if fcs_flag == 0:
        fcs_size = 1 if single_segment else 0
    else:
        fcs_size = (0, 2, 4, 8)[fcs_flag]
    if pos + fcs_size > len(data):
        raise BadFrame("truncated frame header")
    content_size = None
    if fcs_size:
        content_size = int.from_bytes(data[pos:pos + fcs_size], "little")
        if fcs_size == 2:
            content_size += 256  # RFC 8878: the 2-byte form is offset by 256
    pos += fcs_size

    if single_segment:
        # With no window descriptor the whole content is one segment, so
        # the window is the content size.
        window_size = content_size
    else:
        exponent, mantissa = window_descriptor >> 3, window_descriptor & 7
        base = 1 << (10 + exponent)
        window_size = base + (base >> 3) * mantissa

    # Walk block headers to the last block. Each is 3 bytes, little-endian:
    # bit 0 last-block flag, bits 1-2 type, bits 3-23 size.
    while True:
        if pos + 3 > len(data):
            raise BadFrame("truncated block header")
        header = int.from_bytes(data[pos:pos + 3], "little")
        pos += 3
        last, block_type, block_size = header & 1, (header >> 1) & 3, header >> 3
        if block_type == 3:
            raise BadFrame("reserved block type")
        # An RLE block stores one byte, whatever size it expands to.
        pos += 1 if block_type == 1 else block_size
        if pos > len(data):
            raise BadFrame("truncated block")
        if last:
            break

    if has_checksum:
        pos += 4
        if pos > len(data):
            raise BadFrame("truncated checksum")

    return FrameInfo(content_size, window_size, dict_flag != 0, pos)
