# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The SEEK body (A.11).

With the nominal pre-roll fixed at 4, the whole body is a pure function of
duration_ms, quantum_ms, the chapter starts and the payload's record
offsets. This module is that function and nothing else.
"""

import bisect
import struct

NOMINAL_PRE_ROLL = 4  # A.11: exactly 4 packets for codec_id 0x01
PACKET_MS = 20        # A.10


def first_packet(start_ms):
    """P(k): the first packet of a chapter starting at start_ms (A.6)."""
    return start_ms // PACKET_MS


def entry_count(duration_ms, quantum_ms):
    return duration_ms // quantum_ms + 1


def entries(duration_ms, quantum_ms, chapter_starts, record_offsets):
    """Yield (pkt_off, ts_adjust_ms, pre_roll) for every entry.

    chapter_starts is non-decreasing with chapter_starts[0] == 0.
    record_offsets[d] is the byte offset of record d from the first byte of
    AUDI's body.
    """
    n = len(record_offsets)
    for i in range(entry_count(duration_ms, quantum_ms)):
        nominal_ms = i * quantum_ms
        # quantum_ms is a multiple of 20, so this division is exact (A.11).
        nominal_index = nominal_ms // PACKET_MS          # L(i), need not exist
        target = min(nominal_index, n - 1)               # T(i)
        # The chapter containing the nominal time is the last one starting
        # at or before it. That also covers a nominal time equal to
        # duration_ms.
        k = bisect.bisect_right(chapter_starts, nominal_ms) - 1
        decode_start = max(first_packet(chapter_starts[k]),
                           target - NOMINAL_PRE_ROLL)    # D(i)
        # pre_roll is measured from L and not from T. At the final entry,
        # when the quantum divides the duration, that gives 5 and keeps
        # ts_adjust_ms equal to -20 x pre_roll.
        pre_roll = nominal_index - decode_start
        ts_adjust_ms = decode_start * PACKET_MS - nominal_ms
        yield record_offsets[decode_start], ts_adjust_ms, pre_roll


def body(duration_ms, quantum_ms, chapter_starts, record_offsets):
    count = entry_count(duration_ms, quantum_ms)
    out = bytearray(struct.pack("<II", quantum_ms, count))
    for pkt_off, ts_adjust_ms, pre_roll in entries(duration_ms, quantum_ms,
                                                   chapter_starts, record_offsets):
        # u64 pkt_off, s16 ts_adjust_ms, u8 pre_roll, u8 reserved.
        out += struct.pack("<QhBB", pkt_off, ts_adjust_ms, pre_roll, 0)
    return bytes(out)
