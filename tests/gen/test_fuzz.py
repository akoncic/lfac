# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The fuzz targets, replayed.

This is not fuzzing. It runs every seed, and a fixed set of simple
mutations of every seed, through each target built with the plain driver,
under whatever sanitizers the build has. It keeps the targets building and
catches a regression a seed already reaches. The real runs are libFuzzer's:
see tests/fuzz/README.md.

It also checks that the seeds do what seeds are for: that the valid ones
get all the way through the parser they are aimed at.
"""

import os
import random
import subprocess
import tempfile
import unittest

import fuzzseeds
from test_reader import ENV, TOOLS

FUZZ_DIR = os.environ.get("LFAC_FUZZ_DIR")


def mutations(seed, rng, count):
    """Truncations, byte flips, and small splices. Deterministic."""
    for _ in range(count):
        data = bytearray(seed)
        kind = rng.randrange(4)
        if not data:
            data = bytearray(rng.randbytes(rng.randrange(1, 16)))
        elif kind == 0:
            del data[rng.randrange(len(data)):]
        elif kind == 1:
            for _ in range(rng.randrange(1, 4)):
                data[rng.randrange(len(data))] = rng.randrange(256)
        elif kind == 2:
            at = rng.randrange(len(data))
            data[at:at] = rng.randbytes(rng.randrange(1, 9))
        else:
            at = rng.randrange(len(data))
            # The values that most often break length arithmetic.
            data[at:at + 4] = rng.choice([b"\xff\xff\xff\xff", b"\x00\x00\x00\x80",
                                          b"\xff\xff\xff\x7f", b"\x00\x00\x00\x00"])
        yield bytes(data)


@unittest.skipUnless(FUZZ_DIR and os.path.isdir(FUZZ_DIR), "LFAC_FUZZ_DIR is not set")
class Replay(unittest.TestCase):
    def test_seeds_and_their_mutations_run_clean(self):
        rng = random.Random(8)
        all_seeds = fuzzseeds.seeds()
        self.assertEqual(sorted(all_seeds), sorted(fuzzseeds.TARGETS))
        for target in fuzzseeds.TARGETS:
            with self.subTest(target), tempfile.TemporaryDirectory() as d:
                paths = []
                for i, seed in enumerate(all_seeds[target]):
                    for j, data in enumerate([seed] + list(mutations(seed, rng, 12))):
                        p = os.path.join(d, "i%03d-%02d" % (i, j))
                        with open(p, "wb") as f:
                            f.write(data)
                        paths.append(p)
                self.assertGreater(len(paths), 50)
                p = subprocess.run([os.path.join(FUZZ_DIR, "fuzz_" + target), *paths],
                                   capture_output=True, env=ENV, timeout=600)
                self.assertEqual(p.returncode, 0, p.stderr.decode()[-3000:])


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class SeedsReachTheirParsers(unittest.TestCase):
    """A seed that is rejected at the door teaches a fuzzer nothing. These
    rebuild, in Python, the file two of the targets build, and check with
    the real tools that the seed's contents are read."""

    def build(self, sections, foot=b""):
        import struct
        import zlib
        out = bytearray(64)
        offs = {}
        for tag, body in sections:
            offs[tag] = len(out)
            out += struct.pack("<4sIQ", tag, 0, len(body)) + body + bytes(-len(body) % 8)
        flags = (2 if b"TRSC" in offs else 0) | (8 if b"SYNC" in offs else 0)
        struct.pack_into("<4sBBHBBHQQQQQ8s", out, 0, b"LFAC", 1, 0, flags, 1, 1, 960,
                         fuzzseeds.DURATION_MS, offs[b"SEEK"], offs[b"AUDI"], len(out), 64,
                         bytes(8))
        struct.pack_into("<I", out, 0x3C, zlib.crc32(bytes(out[:0x3C])))
        return bytes(out) + struct.pack("<4sIQ", b"FOOT", 0, len(foot)) + foot

    def info(self, data, *flags):
        import json
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "x.lfac")
            with open(path, "wb") as f:
                f.write(data)
            p = subprocess.run([os.path.join(TOOLS, "lfacinfo"), "--json", *flags, path],
                               capture_output=True, env=ENV)
        self.assertEqual(p.returncode, 0, p.stdout.decode() + p.stderr.decode())
        return json.loads(p.stdout)

    def split(self, data, count):
        import struct
        out = []
        for i in range(count - 1):
            n = struct.unpack_from("<H", data, 0)[0]
            out.append(data[2:2 + n])
            data = data[2 + n:]
        return out + [data]

    def test_the_text_seed_reads_its_chunks(self):
        trsc, sync, cdat = self.split(next(fuzzseeds.text_dirs_seeds()), 3)
        data = self.build([(b"META", fuzzseeds.META), (b"PROT", fuzzseeds.PROT),
                           (b"CHAP", fuzzseeds.CHAP2), (b"TRSC", trsc), (b"SYNC", sync),
                           (b"SEEK", fuzzseeds.SEEK4), (b"AUDI", fuzzseeds.AUDI),
                           (b"CDAT", cdat)])
        t = self.info(data, "--text")["text"]
        self.assertEqual(t["transcript"]["chapters"][1]["status"], "ok")
        self.assertGreater(len(t["transcript"]["chapters"][1]["spans"]), 0)
        self.assertGreater(len(t["editions"][0]["chapters"][1]["anchors"]), 0)

    def test_the_footer_seed_verifies(self):
        for foot in list(fuzzseeds.footer_seeds())[:3]:
            data = self.build([(b"META", fuzzseeds.META), (b"PROT", fuzzseeds.PROT),
                               (b"CHAP", fuzzseeds.CHAP2), (b"SEEK", fuzzseeds.SEEK4),
                               (b"AUDI", fuzzseeds.AUDI)], foot)
            self.assertEqual(self.info(data, "--footer")["footer"]["status"], "ok")

    def test_the_nav_seed_seeks(self):
        chap, prot, seek = self.split(next(fuzzseeds.nav_seeds()), 3)
        data = self.build([(b"META", fuzzseeds.META), (b"PROT", prot), (b"CHAP", chap),
                           (b"SEEK", seek), (b"AUDI", fuzzseeds.AUDI)])
        out = self.info(data, "--chapters", "--seek", "3000")
        self.assertEqual(len(out["chapters"]["records"]), 2)
        self.assertEqual(out["seeks"][0]["status"], "ok")


if __name__ == "__main__":
    unittest.main()
