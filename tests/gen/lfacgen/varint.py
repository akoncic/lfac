# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""LEB128 varints under A.1's bounds.

The writer never reads a varint: chunk contents are trusted
(docs/packaging-input.md). This module exists to build chunk fixtures and
to give the Python side the same primitive the C side has.
"""

MAX_LEN = 5  # A.1


class VarintError(ValueError):
    pass


def encode(value):
    """Shortest-form encoding of a value below 2**32 (A.1)."""
    if not 0 <= value < 1 << 32:
        raise VarintError("value out of range")
    out = bytearray()
    while value >= 0x80:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def decode(data, pos=0):
    """Return (value, bytes_used). Enforces all three A.1 bounds."""
    value = 0
    for i in range(MAX_LEN):
        if pos + i >= len(data):
            raise VarintError("truncated")
        b = data[pos + i]
        # The fifth byte holds value bits 28 to 31 only.
        if i == MAX_LEN - 1 and b & 0xF0:
            raise VarintError("too long" if b & 0x80 else "value at or above 2**32")
        value |= (b & 0x7F) << (7 * i)
        if not b & 0x80:
            if b == 0 and i > 0:
                raise VarintError("not shortest form")
            return value, i + 1
    raise VarintError("too long")
