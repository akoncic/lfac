# Fuzz targets

Six targets for the reader, one per parser family:

| Target | Input | What it drives |
|---|---|---|
| `fuzz_header` | A whole file | The fixed header, the section walk, the `AUDI` record walk, the trailer search |
| `fuzz_meta` | A `META` body | The CBOR reader: decode, re-encode, and the checker's well-formed, text and canonical passes |
| `fuzz_nav` | `CHAP`, `PROT` and `SEEK` bodies | Chapter table, protection parameters and key slots, seek lookups, the packet iterator |
| `fuzz_text_dirs` | `TRSC`, `SYNC` and `CDAT` bodies | Both directories, the packed descriptor walk, chunk bounds, zstd under A.8's frame rules |
| `fuzz_chunk_streams` | A decompressed chunk | Span streams at both granularities, anchor streams, translation, and decode-encode agreement |
| `fuzz_footer` | A `FOOT` body | The record walk, the end record, the footer hash, records 0x01, 0x02 and 0x05 |

A parser that sits behind a header CRC is hard to reach with a whole file, so every target
but the first builds a valid file around its input. `fuzz_common.h` says how, and how an
input with several parts is split.

Three of the targets also assert things, and abort when they are false: a stream that
decodes must encode back to the same bytes, a text position must carry neither anchor
flag, and a footer that failed must expose no records.

## Running them

The targets need a clang that ships libFuzzer. Apple's does not.

    # macOS: LLVM from Homebrew (brew install llvm)
    CC=/opt/homebrew/opt/llvm/bin/clang cmake --preset fuzz
    cmake --build --preset fuzz
    tests/fuzz/smoke.sh build/fuzz 60        # every target, 60 s each, in parallel

On Linux the distribution's clang will do: `CC=clang cmake --preset fuzz`.

`smoke.sh` writes the seeds, keeps each target's corpus and log under
`build/fuzz/fuzz-work/`, and exits non-zero if any target found something. To run one
target for longer, or to replay a crash file:

    build/fuzz/tests/fuzz/fuzz_meta -max_total_time=3600 corpus/ seeds/meta
    build/fuzz/tests/fuzz/fuzz_meta crash-<hash>

## The nightly run

`.github/workflows/fuzz.yml` runs each target for four hours every night, 24 CPU-hours in
all, and uploads any input that crashed one. It can also be started by hand with a shorter
time.

## Memory

The nightly run and `smoke.sh` set `ASAN_OPTIONS=malloc_context_size=0`, so ASan records no
call stack for an allocation or a free. Without it ASan keeps every distinct allocation
stack for the life of the process. `fuzz_meta` allocates inside the CBOR walk's recursion,
which gives the fuzzer an endless supply of new stacks, and its memory grows until it
reaches `-rss_limit_mb`. Run 1 of the fuzz workflow
([47891813481](https://github.com/akoncic/lfac/actions/runs/47891813481)) ended that way:
`fuzz_meta` stopped with an out-of-memory error after 1 h 45 min at 2048 MB, with 25 MB of
live heap. The other five targets finished their four hours between 173 and 491 MB.

Resident memory of `fuzz_meta` over ten minutes, from the five seeds and an empty corpus
(clang 18.1.3, Ubuntu 24.04 arm64 in Docker, one run per setting):

| `ASAN_OPTIONS` | 1 min | 5 min | 10 min |
|---|---|---|---|
| default | 550 MB | 807 MB | 1025 MB |
| `malloc_context_size=0` | 620 MB | 620 MB | 638 MB |
| `quarantine_size_mb=1` | 81 MB | 123 MB | 191 MB |
| both | 59 MB | 60 MB | 60 MB |

A smaller quarantine lowers the level and does not stop the growth, and it weakens
use-after-free detection, so only the first option is set.

What it costs: a report of a heap error still has the stack of the access that faulted,
and no longer says where the block was allocated or freed. To get those, replay the crash
file without the option:

    ASAN_OPTIONS= build/fuzz/tests/fuzz/fuzz_meta crash-<hash>

## Without libFuzzer

In an ordinary build the same sources are linked with `standalone.c`, a driver that runs
each file named on its command line through the target once. `tests/gen/test_fuzz.py`
uses those in the normal test suite: every seed and a fixed set of mutations of each,
under the sanitizers. That is a regression check and keeps the targets compiling. It is
not fuzzing.

## Seeds

`tests/gen/fuzzseeds.py` cuts them from the golden definitions and the fixture book, in
the shape each target expects. `test_fuzz.py` checks that the valid ones get all the way
through the parser they are aimed at.

## Leaks

libFuzzer finds leaks through LeakSanitizer, which does not run on macOS arm64. A
smoke run on a Mac therefore checks for crashes and sanitizer errors and not for leaks.
The Linux nightly job checks for both.
