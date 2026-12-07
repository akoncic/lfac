# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The invalid-file corpus.

For every invalid file, the rules lfacconform reports as failed equal the
file's listed fail set, and the rules it reports as not evaluated equal
the set A.15's Needs column implies. Nobody writes the second set by hand:
invalid.expected_not_evaluated derives it from lfacgen/rules.py's copy of
the column and from three facts read off the file.

The golden files' side (every one conforming, keys supplied) is in
test_golden.py.
"""

import json
import os
import subprocess
import tempfile
import unittest

import invalid
from lfacgen import rules
from test_reader import ENV, TOOLS


@unittest.skipUnless(TOOLS, "LFAC_TOOLS_DIR is not set")
class Corpus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.entries = list(invalid.corpus())

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def conform(self, name, data, *flags):
        path = os.path.join(self.dir.name, name + ".lfac")
        with open(path, "wb") as f:
            f.write(data)
        p = subprocess.run([os.path.join(TOOLS, "lfacconform"), "--json", *flags, path],
                           capture_output=True, env=ENV, timeout=300)
        self.assertIn(p.returncode, (0, 1, 4), p.stderr.decode())
        return json.loads(p.stdout), p.returncode

    def test_every_file_gives_exactly_its_two_sets(self):
        for name, data, must_fail, has_sync in self.entries:
            with self.subTest(name):
                out, code = self.conform(name, data)
                self.assertEqual({f["rule"] for f in out["fail"]}, set(must_fail), out["fail"])
                self.assertEqual({n["rule"] for n in out["not_evaluated"]},
                                 invalid.expected_not_evaluated(data, must_fail, has_sync),
                                 out["not_evaluated"])
                self.assertEqual((out["verdict"], code), ("non-conforming", 1))
                # Nothing is left unaccounted for: every rule is in exactly
                # one of the three lists.
                self.assertEqual(len(out["pass"]) + len(out["fail"]) +
                                 len(out["not_evaluated"]), 56)
                self.assertEqual(out["not_implemented"], [])

    def test_there_is_a_file_for_every_rule_that_can_fail(self):
        covered = {r for _, _, must_fail, _ in self.entries for r in must_fail}
        self.assertEqual(covered, invalid.ALL - invalid.CANNOT_FAIL)
        self.assertEqual(len(invalid.ALL), 56)

    def test_some_file_fails_each_rule_alone(self):
        # Extra failures are allowed where they cannot be avoided, but a
        # rule that is only ever seen failing beside another has not been
        # shown to fail on its own account.
        alone = {must_fail[0] for _, _, must_fail, _ in self.entries if len(must_fail) == 1}
        # Five cannot, in a small file, for these reasons:
        #   AUDI-PLEN-NONZERO     a plen of 0 also stops the tiling walk
        #   CDAT-CHUNK-LEN        over 256 MiB in a small file overruns CDAT
        #   FOOT-SAMPLES-RANGE    total_samples past N x 960 cannot have
        #                         duration_ms as its ceiling either
        #   SEEK-PKTOFF-BOUNDS    a pkt_off outside AUDI is also not the
        #                         offset A.11's formulas give
        #   HDR-DURATION-RECORDS  the fixture's wrong duration_ms also
        #                         disagrees with record 0x05 and SEEK
        self.assertEqual(invalid.ALL - invalid.CANNOT_FAIL - alone,
                         {"AUDI-PLEN-NONZERO", "CDAT-CHUNK-LEN", "FOOT-SAMPLES-RANGE",
                          "SEEK-PKTOFF-BOUNDS", "HDR-DURATION-RECORDS"})

    def test_names_are_unique(self):
        names = [n for n, _, _, _ in self.entries]
        self.assertEqual(len(names), len(set(names)))

    def test_the_required_cases_are_covered(self):
        names = {n for n, _, _, _ in self.entries}
        missing = [row for row, name in invalid.REQUIRED_CASES if name is not None
                   and name not in names]
        self.assertEqual(missing, [])
        # Two rows have no file, each for a stated reason.
        self.assertEqual([row for row, name in invalid.REQUIRED_CASES if name is None],
                         ["a file truncated mid-section",
                          "a section starting off the 8-byte boundary"])

    def test_the_reader_role_never_reports_more(self):
        # A.15: some rules are hard for a writer and soft or absent for a
        # reader. Judged as a reader, a file fails a subset of what it
        # fails as a writer's output.
        for name, data, must_fail, _ in self.entries:
            with self.subTest(name):
                out, _ = self.conform(name, data, "--as-reader")
                self.assertLessEqual({f["rule"] for f in out["fail"]}, set(must_fail))

    def test_the_corpus_can_be_written_out(self):
        out = os.path.join(self.dir.name, "written")
        invalid.main(["--write", out])
        with open(os.path.join(out, "expected.json")) as f:
            expected = json.load(f)
        self.assertEqual(len(expected), len(self.entries))
        self.assertEqual(sorted(n[:-5] for n in os.listdir(out) if n.endswith(".lfac")),
                         sorted(expected))


BENCH = os.path.join(os.path.dirname(TOOLS), "bench") if TOOLS else None
RUN_PY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "bench", "run.py")


@unittest.skipUnless(BENCH and os.path.exists(os.path.join(BENCH, "bench_condition")),
                     "the benchmark tools were not built")
class BenchmarkHarness(unittest.TestCase):
    """The harness runs end to end and its arithmetic holds, on one short
    synthetic title. This says nothing about any codec: the real run is
    over real audiobooks, and docs/benchmarks.md has its results."""

    def test_it_runs_and_the_numbers_add_up(self):
        import csv
        import sys
        import signals
        with tempfile.TemporaryDirectory() as d:
            corpus, out = os.path.join(d, "corpus"), os.path.join(d, "out")
            os.mkdir(corpus)
            a = signals.speech(70.0, 44100, phrase=2.0)
            signals.write_wav(os.path.join(corpus, "one.wav"), 44100, a, a)
            p = subprocess.run([sys.executable, RUN_PY, "--corpus", corpus, "--build",
                                os.path.dirname(TOOLS), "--out", out],
                               capture_output=True, env=ENV, timeout=600)
            self.assertEqual(p.returncode, 0, p.stderr.decode()[-2000:])
            names = sorted(os.listdir(out))
            self.assertEqual([n.rsplit(".", 1)[1] for n in names], ["csv", "json", "md"])
            with open(os.path.join(out, names[0])) as f:
                rows = list(csv.DictReader(f))
            with open(os.path.join(out, names[1])) as f:
                meta = json.load(f)
        by = {(r["codec"], r["variant"]): r for r in rows}
        # The identical channels were folded: everything downstream is mono.
        self.assertTrue(meta["profile"][0]["identical_channels"])
        self.assertEqual(by[("lfac", "auto")]["channels"], "1")
        # A.10: record framing is exactly 2 bytes per 20 ms, 0.8 kbps.
        self.assertAlmostEqual(float(by[("lfac", "auto")]["framing_kbps"]), 0.8, delta=0.002)
        # The narration override moves the rate the right way.
        rates = [float(by[("lfac", v)]["kbps"]) for v in ("12k", "16k", "20k", "24k")]
        self.assertEqual(rates, sorted(rates))
        # The Ogg file holds the same packets: it differs from the LFAC
        # file only by container bytes, which are small either way.
        lf, og = int(by[("lfac", "auto")]["bytes"]), int(by[("ogg-opus", "auto")]["bytes"])
        self.assertLess(abs(lf - og), 0.1 * lf)
        self.assertEqual(meta["profile"][0]["seek_bytes"], meta["profile"][0]["seek_predicted"])
        self.assertLess(float(by[("lfac", "auto-dtx")]["kbps"]),
                        float(by[("lfac", "auto")]["kbps"]) + 0.01)
        if meta["have_mp3"]:
            self.assertAlmostEqual(float(by[("mp3", "64k")]["kbps"]), 64.0, delta=1.5)
        if meta["have_aac"]:
            self.assertAlmostEqual(float(by[("aac-lc", "64k")]["kbps"]), 64.0, delta=1.5)


class NeedsColumn(unittest.TestCase):
    def test_the_copy_names_every_rule_and_only_rules(self):
        for rule, needs in rules.NEEDS.items():
            for n in needs:
                self.assertTrue(n == "FOOTER" or n in rules.NEEDS, (rule, n))
        self.assertEqual(rules.ALL, frozenset(rules.NEEDS))


if __name__ == "__main__":
    unittest.main()
