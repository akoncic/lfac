# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""CBOR for META (A.5), hand-written.

Encoding is RFC 8949 section 4.2.1 core deterministic encoding with A.5's
one deviation, D1: every float is binary64. A generic CBOR library in
canonical mode would pick the shortest float width and not produce
conforming META, which is why this is not a dependency.

Values are passed around already encoded, as bytes. That keeps the sort
rule simple (map keys sort by their encoded form) and lets an unknown key's
value be carried verbatim.
"""

import struct


def _head(major, n):
    """Shortest-form head for major type and argument n."""
    if n < 24:
        return bytes([(major << 5) | n])
    if n < 1 << 8:
        return bytes([(major << 5) | 24, n])
    if n < 1 << 16:
        return bytes([(major << 5) | 25]) + n.to_bytes(2, "big")
    if n < 1 << 32:
        return bytes([(major << 5) | 26]) + n.to_bytes(4, "big")
    if n < 1 << 64:
        return bytes([(major << 5) | 27]) + n.to_bytes(8, "big")
    raise ValueError("argument does not fit 64 bits")


def uint(n):
    if n < 0:
        raise ValueError("negative")
    return _head(0, n)


def bstr(b):
    return _head(2, len(b)) + bytes(b)


def tstr(s):
    b = s.encode("utf-8")
    return _head(3, len(b)) + b


def float64(x):
    # D1: always major type 7, additional information 27, whatever the value.
    return b"\xfb" + struct.pack(">d", float(x))


def array(items):
    items = list(items)
    return _head(4, len(items)) + b"".join(items)


def map_(pairs):
    """pairs: iterable of (encoded_key, encoded_value).

    Keys are sorted in the bytewise lexicographic order of their encoded
    forms (A.5). A repeated key is the caller's bug, so it raises.
    """
    pairs = sorted(pairs, key=lambda kv: kv[0])
    for a, b in zip(pairs, pairs[1:]):
        if a[0] == b[0]:
            raise ValueError("duplicate map key")
    return _head(5, len(pairs)) + b"".join(k + v for k, v in pairs)


# Nesting deeper than this is refused. The C writer uses the same number
# (LFAC_CBOR_MAX_DEPTH), because both writers must reject the same inputs.
MAX_DEPTH = 64


class NotWellFormed(ValueError):
    pass


class Tagged(ValueError):
    pass


def check_untagged_item(data):
    """Check that data is exactly one well-formed CBOR item with no tags.

    Used for the `extra` values of a packaging input, which are copied into
    META verbatim. Well-formed is RFC 8949's term: it allows
    indefinite-length items and does not require text to be valid UTF-8.
    Whether an unknown value must also be deterministic is an open question
   . This follows packaging-input.md as
    written: well-formed and untagged.
    """
    end = _item(data, 0, allow_break=False, depth=0)
    if end != len(data):
        raise NotWellFormed("trailing bytes after the item")


_BREAK = object()


def _item(data, pos, allow_break, depth):
    """Walk one item starting at pos. Return the position after it, or
    _BREAK if the item was a break code and one is allowed here."""
    if depth > MAX_DEPTH:
        raise NotWellFormed("nested too deeply")
    if pos >= len(data):
        raise NotWellFormed("truncated")
    ib = data[pos]
    major, info = ib >> 5, ib & 0x1F
    pos += 1

    if info < 24:
        arg, indefinite = info, False
    elif info <= 27:
        size = 1 << (info - 24)
        if pos + size > len(data):
            raise NotWellFormed("truncated")
        arg, indefinite = int.from_bytes(data[pos:pos + size], "big"), False
        pos += size
    elif info == 31:
        arg, indefinite = None, True
    else:
        raise NotWellFormed("reserved additional information")

    if major in (0, 1):
        if indefinite:
            raise NotWellFormed("indefinite integer")
        return pos

    if major in (2, 3):
        if not indefinite:
            if pos + arg > len(data):
                raise NotWellFormed("truncated")
            return pos + arg
        # Indefinite string: definite chunks of the same major type, then
        # a break.
        while True:
            if pos >= len(data):
                raise NotWellFormed("truncated")
            if data[pos] == 0xFF:
                return pos + 1
            if data[pos] >> 5 != major or data[pos] & 0x1F == 31:
                raise NotWellFormed("bad chunk in indefinite string")
            pos = _item(data, pos, allow_break=False, depth=depth + 1)

    if major in (4, 5):
        per_entry = 1 if major == 4 else 2
        if not indefinite:
            if arg * per_entry > len(data) - pos:
                raise NotWellFormed("more entries than bytes")
            for _ in range(arg * per_entry):
                pos = _item(data, pos, allow_break=False, depth=depth + 1)
            return pos
        count = 0
        while True:
            nxt = _item(data, pos, allow_break=True, depth=depth + 1)
            if nxt is _BREAK:
                if count % per_entry:
                    raise NotWellFormed("map key with no value")
                return pos + 1
            pos = nxt
            count += 1

    if major == 6:
        raise Tagged("CBOR tag")

    # Major type 7.
    if indefinite:
        if allow_break:
            return _BREAK
        raise NotWellFormed("break outside an indefinite item")
    if info == 24 and arg < 32:
        raise NotWellFormed("two-byte simple value below 32")
    return pos
