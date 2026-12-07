# tests/gen

The Python fixture generator: a second, independent writer of LFAC files. It reads a
packaging input (`docs/packaging-input.md`) and shares no code with `liblfac`.

## Setup

```bash
python3 -m venv .venv
```

```bash
.venv/bin/python -m pip install --require-hashes -r tests/gen/requirements.txt
```

## Use

Build a file from a packaging input directory:

```bash
.venv/bin/python tests/gen/gen.py <input-directory> <output-file>
```

Exit status is 0 on success and 2 when the input is rejected. A rejection prints its class
from `docs/packaging-input.md` and the reason.

Run the tests:

```bash
.venv/bin/python -m unittest discover -s tests/gen
```

`ctest` runs the same tests when `.venv` exists.

## What is here

| File | What it does |
|---|---|
| `lfacgen/pinput.py` | Loads and checks a packaging input. Rejection classes 1 and 2, and the class 3 checks that need no layout |
| `lfacgen/writer.py` | Lays out the canonical file: sections, offsets, derived fields, checksums, footer |
| `lfacgen/seek.py` | The `SEEK` body from A.11's formulas |
| `lfacgen/protect.py` | A.6's protection pass, with counter mode built one AES block at a time |
| `lfacgen/cbor.py` | Deterministic CBOR for `META`, and the well-formed, untagged check for unknown values |
| `lfacgen/zframe.py` | Reads a zstd frame header and its extent without decompressing |
| `lfacgen/varint.py`, `lfacgen/chunks.py` | Fixture helpers: varints, span and anchor streams, chunk compression. The writer does not use them |
| `check_env.py` | Checks the pinned packages against A.1, FIPS-197 and A.6 |
| `test_lfacgen.py` | The tests |

## What the tests anchor to

Expected values are written out by hand from the addendum and from published vectors, not
produced by the code under test:

- A.6's audio vector, full-packet and with `subsample_enc_len` 16.
- A.8's four chunk vectors, including the one across the 1 MiB segment boundary.
- The figures for a 10-hour file at a 2000 ms quantum: 18 001 entries, a 216 020-byte body, a 216 040-byte framed
  extent, and a final entry with `pre_roll` 5 and `ts_adjust_ms` -100.
- The worked example in `docs/packaging-input.md`, including its rejected variant.
- The exact `META` bytes of that example.

The tests read files back through a small parser of their own, which shares no code with
the writer's layout functions.

## Fixtures for the C tools

`test_reader.py` and the files after it build fixtures and run the C tools on them. They need
`LFAC_TOOLS_DIR` to point at the built tools, and `test_decoder.py` also needs
`LFAC_TEST_TOOLS_DIR` for the helpers in `tests/tools/`. `ctest` sets both. Without them
those tests are skipped.

`test_encoder.py` needs `lfacenc`, which is built only when libsndfile, libsoxr and libebur128
are installed (`third_party/README.md`). Without it those tests are skipped.

One encoder test needs files that are not in the repository: the EBU Tech 3341 and
3342 loudness signals. Put them in `tests/fixtures/ebu/`, or point `LFAC_EBU_DIR` at them.
Until then that test is skipped with a message that says so. See
`tests/fixtures/ebu/README.md`.

`LFAC_PRINT_MEASUREMENTS=1` makes the reset-dip test print the levels it measured.

| File | What it does |
|---|---|
| `lfacgen/raw.py` | Takes a valid file apart into header fields, sections and footer records, and lays them out again after a test has changed one |
| `lfacgen/rules.py` | A copy of A.15's Needs column. The expected "not evaluated" set of each invalid file is computed from it |
| `test_reader.py` | The invalid files with their expected failures, the reader-only fixtures, and the truncation and corruption sweeps |
| `test_writer.py` | Both writers on the same packaging inputs, compared byte for byte. The bad inputs both must reject. Invalid files for the `META` rules |
| `test_chapters_seek.py` | Random programs through both writers. The 10-hour figures on the C writer's output. Seek lookups through the reader. Invalid files for the `CHAP` and `SEEK` rules |
| `test_decoder.py` | `lfacdec` against a plain libopus decode of the checked-in packets: whole programs, seeks, gain. Packets that are not one 20 ms frame |
| `test_encoder.py` | `lfacenc` on synthetic sources from `signals.py`: packets, lengths, chapter times, normalization, the pause map and waveform, resets, classes, refusals. The EBU loudness signals, when supplied |
| `signals.py` | The synthetic sources: speech-like, a held chord, tones, room tone |
| `test_text.py` | Transcript and sync: round trips through the C reader, audio-to-text translation, `CDAT` layout, both writers on chunk inputs, invalid files for the text rules, and `lfacenc` with text in the manifest |
| `book.py` | The small book the text tests use, and the script that wrote its compressed chunks to `tests/fixtures/chunks/` |
| `test_protection.py` | Protection: round trips, confinement of the difference, the files that hold the known-answer vectors, decoding with all keys and with one chapter's, encrypted chunks, and `lfacconform` with and without keys |
| `goldens.py` | The sixteen golden files: what each is built from, and the script that froze them |
| `test_golden.py` | Rebuilds every golden with both writers and compares with the frozen bytes in `tests/golden/` |
| `invalid.py` | The invalid-file corpus: every invalid file the tests use, with the rules each must fail. `--write <dir>` writes them out with their expected results |
| `test_conformance_bench.py` | Every corpus file against `lfacconform`, the list of required cases, and a short end-to-end run of the benchmark harness |
| `fuzzseeds.py` | Seed inputs for the fuzz targets in `tests/fuzz/` |
| `test_fuzz.py` | Replays the seeds, and fixed mutations of them, through the fuzz targets built with the plain driver |

Fixtures are built at test time and not committed. The exceptions are the bytes a golden
file must not depend on a library version for: the Opus packets and compressed chunks
under `tests/fixtures/`, and the golden files themselves under `tests/golden/`.

## Not here yet

Nothing is outstanding here. The fuzz targets themselves are in `tests/fuzz/`.

## Packages

`requirements.txt` pins exact versions with hashes.

| Package | Version | Used for |
|---|---|---|
| `xxhash` | 4.1.0 | XXH64 |
| `zstandard` | 0.25.0 | zstd frames for fixtures. Bundles libzstd 1.5.7, the same version the C side vendors |
| `cryptography` | 50.0.2 | AES-128 on single blocks only |
| `cffi` | 2.1.1 | Required by `cryptography` |
| `pycparser` | 3.12 | Required by `cffi` |

CRC-32 comes from the standard library's `zlib`.
