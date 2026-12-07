# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The frozen golden files.

Every run rebuilds each golden with both writers from its definition in
goldens.py and compares the result with the frozen bytes. A difference is
a bug in a writer or a change to the format. It is never fixed by
replacing the frozen file without a documented decision.
"""

import hashlib
import json
import os
import subprocess
import tempfile
import unittest

import goldens
from test_reader import ENV, TOOLS

needs_tools = unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
EXPECTED = [
    "minimal", "chapters", "transcript-sentence", "transcript-word", "sync-2ed",
    "protected-title-key", "protected-chapter-keys", "protected-subsample", "chunk-encrypted",
    "empty-span-chapter", "large-quantum", "pause-map", "cover-and-waveform", "exact-length",
    "no-exact-length", "chunk-over-1mib",
]


def frozen(name, ext=".lfac", mode="rb"):
    with open(os.path.join(goldens.GOLDEN_DIR, name + ext), mode) as f:
        return f.read()


class Frozen(unittest.TestCase):
    def test_the_set_is_complete(self):
        self.assertEqual([n for n, _ in goldens.GOLDENS], EXPECTED)
        on_disk = sorted(n[:-5] for n in os.listdir(goldens.GOLDEN_DIR) if n.endswith(".lfac"))
        self.assertEqual(on_disk, sorted(EXPECTED))

    def test_checksums(self):
        sums = dict(reversed(line.split()) for line in
                    frozen("SHA256SUMS", "", "r").splitlines())
        self.assertEqual(sorted(sums), sorted(n + ".lfac" for n in EXPECTED))
        for name in EXPECTED:
            with self.subTest(name):
                self.assertEqual(hashlib.sha256(frozen(name)).hexdigest(), sums[name + ".lfac"])

    def test_the_python_writer_still_produces_each_one(self):
        for name in EXPECTED:
            with self.subTest(name):
                self.assertEqual(bytes(goldens.get(name).build()), frozen(name))

    def test_protected_goldens_have_their_keys(self):
        for name in EXPECTED:
            keys = goldens.keys_of(goldens.get(name))
            path = os.path.join(goldens.GOLDEN_DIR, name + ".keys")
            with self.subTest(name):
                self.assertEqual(os.path.exists(path), keys is not None)
                if keys:
                    self.assertEqual(frozen(name, ".keys", "r"), keys)


@needs_tools
class FrozenAgainstTheTools(unittest.TestCase):
    def test_both_writers_the_checker_and_the_dump(self):
        # goldens.make builds with the Python writer and with lfacpack,
        # requires the two to agree, and requires lfacconform to report
        # "conforming" with all 56 rules evaluated, keys supplied.
        for name in EXPECTED:
            with self.subTest(name):
                data, dump, _ = goldens.make(name, TOOLS)
                self.assertEqual(data, frozen(name))
                self.assertEqual(json.loads(dump), json.loads(frozen(name, ".json", "r")))

    def test_the_frozen_files_themselves_conform(self):
        for name in EXPECTED:
            with self.subTest(name):
                cmd = [os.path.join(TOOLS, "lfacconform"), "--json"]
                keys = os.path.join(goldens.GOLDEN_DIR, name + ".keys")
                if os.path.exists(keys):
                    cmd += ["--keys", keys]
                p = subprocess.run(cmd + [os.path.join(goldens.GOLDEN_DIR, name + ".lfac")],
                                   capture_output=True, env=ENV, timeout=300)
                out = json.loads(p.stdout)
                self.assertEqual((p.returncode, out["verdict"]), (0, "conforming"), out["fail"])
                self.assertEqual(out["not_evaluated"], [])
                self.assertEqual(len(out["pass"]), 56)

    def test_protected_goldens_unprotect_to_their_canonical(self):
        for name in EXPECTED:
            inp = goldens.get(name)
            if goldens.keys_of(inp) is None:
                continue
            with self.subTest(name), tempfile.TemporaryDirectory() as d:
                out = os.path.join(d, "clear.lfac")
                p = subprocess.run([os.path.join(TOOLS, "lfacunprotect"), "--keys",
                                    os.path.join(goldens.GOLDEN_DIR, name + ".keys"),
                                    os.path.join(goldens.GOLDEN_DIR, name + ".lfac"), out],
                                   capture_output=True, env=ENV, timeout=300)
                self.assertEqual(p.returncode, 0, p.stderr.decode())
                with open(out, "rb") as f:
                    self.assertEqual(f.read(), bytes(goldens.canonical_of(inp).build()))


if __name__ == "__main__":
    unittest.main()
