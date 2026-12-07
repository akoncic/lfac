# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Check that the pinned tests/gen packages behave as the addendum needs.

This is not the fixture generator. It proves the Python side has the same
primitives the C side has, against the same published values: A.1's check
values, FIPS-197, and the first block of A.6's audio vector. If this fails,
no fixture built by tests/gen can be trusted.

Run: python tests/gen/check_env.py
"""

import sys
import zlib

import xxhash
import zstandard
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

FAILURES = []


def check(name, condition):
    if not condition:
        FAILURES.append(name)
        print("FAIL: " + name)


def aes128_block(key, block):
    # One block at a time. The counter mode is built
    # by the caller from A.6's counter block. No library CTR mode is used.
    encryptor = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
    return encryptor.update(block) + encryptor.finalize()


def main():
    # A.1: CRC-32/ISO-HDLC check value.
    check("crc32 check value", zlib.crc32(b"123456789") == 0xCBF43926)

    # A.1: XXH64 with seed 0, and the canonical big-endian byte order used
    # for META.cover_ref.hash.
    check("xxh64 empty", xxhash.xxh64_intdigest(b"", seed=0) == 0xEF46DB3751D8E999)
    check("xxh64 123456789",
          xxhash.xxh64_intdigest(b"123456789", seed=0) == 0x8CB841DB40E6AE83)
    check("xxh64 canonical bytes",
          xxhash.xxh64_digest(b"123456789", seed=0) == bytes.fromhex("8cb841db40e6ae83"))

    # zstd: the frame magic on disk is 28 B5 2F FD (A.15), and the frame
    # carries its content size (A.8).
    data = b"the quick brown fox jumps over the lazy dog"
    frame = zstandard.ZstdCompressor(level=19, write_content_size=True).compress(data)
    check("zstd magic bytes", frame[:4] == bytes.fromhex("28b52ffd"))
    check("zstd content size", zstandard.frame_content_size(frame) == len(data))
    check("zstd round trip", zstandard.ZstdDecompressor().decompress(frame) == data)

    # AES-128, FIPS-197 Appendix C.1.
    key = bytes(range(16))
    check("aes fips-197",
          aes128_block(key, bytes.fromhex("00112233445566778899aabbccddeeff"))
          == bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a"))

    # A.6 audio vector, first block: nonce, s = 593096 as 6 bytes big-endian,
    # j = 0 as 2 bytes big-endian. Plaintext is 00 01 02 ... 0F.
    counter = (bytes.fromhex("a0a1a2a3a4a5a6a7") + (593096).to_bytes(6, "big")
               + (0).to_bytes(2, "big"))
    keystream = aes128_block(key, counter)
    cipher = bytes(k ^ p for k, p in zip(keystream, range(16)))
    check("a.6 audio vector block 0",
          cipher == bytes.fromhex("98b21f94dfee8adb06d7cdb53d161a3e"))

    if FAILURES:
        print("%d check(s) failed" % len(FAILURES))
        return 1
    print("tests/gen environment ok: libzstd %s" % ".".join(map(str, zstandard.ZSTD_VERSION)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
