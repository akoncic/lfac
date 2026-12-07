# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Build transcript and sync chunks for fixtures (A.8, A.9).

The writer does not use this: it is handed compressed chunks and trusts
what is inside them. This is the fixture side, which has to produce those
chunks from spans and anchors.
"""

import zstandard

from . import varint

AUDIO_ONLY, TEXT_ONLY = 1 << 0, 1 << 1   # A.9 aflags


def span_stream(spans, word_level):
    """spans: (start_delta_ms, dur_ms, text, words). words is a list of
    (w_start_delta_ms, w_off, w_len), used only at word granularity."""
    out = bytearray()
    for start_delta, dur, text, words in spans:
        encoded = text.encode("utf-8")
        out += varint.encode(start_delta) + varint.encode(dur)
        out += varint.encode(len(encoded)) + encoded
        if word_level:
            # word_count is present iff granularity is 0x02 (A.8).
            out += varint.encode(len(words))
            for w_start, w_off, w_len in words:
                out += varint.encode(w_start) + varint.encode(w_off) + varint.encode(w_len)
    return bytes(out)


def anchor_stream(anchors):
    """anchors: (audio_delta_ms, aflags, locator_bytes)."""
    out = bytearray()
    for audio_delta, aflags, locator in anchors:
        out += varint.encode(audio_delta) + bytes([aflags])
        out += varint.encode(len(locator)) + locator
    return bytes(out)


def compress(raw, level=19):
    """One zstd frame under A.8's rules: content size in the header, no
    dictionary, window capped at 8 MiB."""
    params = zstandard.ZstdCompressionParameters.from_level(
        level, source_size=len(raw), window_log=min(23, max(10, len(raw).bit_length())),
        write_content_size=True, write_checksum=False, write_dict_id=False)
    return zstandard.ZstdCompressor(compression_params=params).compress(raw)
