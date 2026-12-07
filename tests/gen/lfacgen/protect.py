# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The protection pass (A.6), applied in place to a canonical file.

The steps run in A.6's order, because each feeds the checksums of a later
one. No offset changes and no byte moves.

Counter mode is built here, one AES block at a time, from A.6's counter
block. No library CTR mode is used: those increment the whole 16-byte block
as one integer and would carry out of j into the sequence field.
"""

import struct

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from . import seek
from .errors import RULE, Rejected
from .zframe import MAGIC

SEGMENT_LEN = 1 << 20     # A.8: 1 MiB chunk segments
BLOCK_LEN = 16


class _Aes:
    """AES-128 on whole blocks. ECB has no state between blocks, so one
    encryptor serves every block under a key."""

    def __init__(self, key):
        self._enc = Cipher(algorithms.AES(key), modes.ECB()).encryptor()

    def keystream(self, nonce, sequence, first_block, n_bytes):
        # Counter block: nonce (8) || sequence as u48 big-endian (6) ||
        # j as u16 big-endian (2). Three separate fields (A.6).
        n_blocks = -(-n_bytes // BLOCK_LEN)
        prefix = nonce + sequence.to_bytes(6, "big")
        counters = b"".join(prefix + j.to_bytes(2, "big")
                            for j in range(first_block, first_block + n_blocks))
        return self._enc.update(counters)[:n_bytes]


def _xor_into(buf, off, stream):
    n = len(stream)
    buf[off:off + n] = (int.from_bytes(buf[off:off + n], "big")
                        ^ int.from_bytes(stream, "big")).to_bytes(n, "big")


def chunk_sequence(domain, segment, chapter):
    """A.8: bit 47 always set, then 7 bits of domain, 8 bits of segment
    index, 32 bits of chapter index."""
    return (1 << 47) | (domain << 40) | (segment << 32) | chapter


def apply(buf, layout, pin):
    from . import writer  # for the two checksum helpers; avoids a cycle at import

    prot = pin["protection"]
    p = prot["protect"]
    nonce, keys = p["nonce"], p["keys"]
    ciphers = [_Aes(key) for _, key in keys]

    # Step 1: header flag bit 0 and enc_nonce at 0x34.
    flags = struct.unpack_from("<H", buf, 0x06)[0] | 1
    struct.pack_into("<H", buf, 0x06, flags)
    buf[0x34:0x3C] = nonce

    # Step 2: scheme, subsample_enc_len and every key ID. key_granularity
    # and key_count are not touched.
    b = layout.prot_body_off
    buf[b] = p["scheme"]
    struct.pack_into("<H", buf, b + 2, p["subsample_enc_len"])
    for i, (key_id, _) in enumerate(keys):
        buf[b + 8 + 16 * i:b + 24 + 16 * i] = key_id

    # Step 3: header CRC.
    writer._write_header_crc(buf)

    # Step 4: each AUDI payload. Length prefixes stay cleartext.
    # Per-chapter spans are on the packet lattice: key_ids[k] covers
    # P(k) <= s < P(k+1). Walking the chapters alongside the packets
    # re-selects the key at every P(k).
    starts = [seek.first_packet(c["start_ms"]) for c in pin["chapters"]]
    k = 0
    for s, (rec_off, plen) in enumerate(zip(layout.record_offsets, layout.plens)):
        if prot["per_chapter"]:
            while k + 1 < len(starts) and starts[k + 1] <= s:
                k += 1
            cipher = ciphers[k]
        else:
            cipher = ciphers[0]
        # Scheme 0x02 encrypts only the first min(plen, subsample_enc_len)
        # bytes.
        n = plen if p["scheme"] == 1 else min(plen, p["subsample_enc_len"])
        payload_off = layout.audi_body_off + rec_off + 2
        _xor_into(buf, payload_off, cipher.keystream(nonce, s, 0, n))

    # Step 5: chunk bodies of each section that carries the election.
    # Exactly comp_len bytes at chunk_off. Padding between chunks is not
    # encrypted.
    for domain, chapter, chunk_off, comp_len in layout.chunks:
        elected = prot["elect_trsc"] if domain == 0 else prot["elect_sync"]
        if not elected:
            continue
        cipher = ciphers[chapter] if prot["per_chapter"] else ciphers[0]
        for seg_start in range(0, comp_len, SEGMENT_LEN):
            # The whole counter block is rebuilt at each 1 MiB segment, with
            # j starting again at 0. One sequence value per segment keeps j
            # within 16 bits.
            seg_len = min(SEGMENT_LEN, comp_len - seg_start)
            sequence = chunk_sequence(domain, seg_start // SEGMENT_LEN, chapter)
            _xor_into(buf, chunk_off + seg_start,
                      cipher.keystream(nonce, sequence, 0, seg_len))
        # CHUNK-ENC-CONJUNCTION tests for ciphertext by the absence of the
        # zstd magic. A ciphertext that happens to start with it would fail
        # the rule, so the writer refuses.
        if bytes(buf[chunk_off:chunk_off + 4]) == MAGIC:
            raise Rejected(RULE, "an encrypted chunk begins with the zstd magic "
                                 "(CHUNK-ENC-CONJUNCTION)")

    # Step 6: record 0x02. Same length as before, so it is rewritten in
    # place.
    body = writer.checksum_record_body(buf, layout)
    buf[layout.rec02_off + 6:layout.rec02_off + 6 + len(body)] = body

    # Step 7: the footer hash, last of all, because it covers record 0x02.
    struct.pack_into("<Q", buf, layout.end_off + 6 + 16, writer.footer_hash(buf, layout))
