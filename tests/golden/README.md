# Golden files

Sixteen conforming LFAC files, frozen.

**A golden is a file both writers agree on.** Each was built from the same packaging input
by the C writer and by the Python writer in `tests/gen/`, compared byte for byte, and
checked by `lfacconform` with all 56 rules evaluated and keys supplied, before it was
written here.

**These files do not change.** A test that fails against one of them has found a bug in a
writer or a change to the format. It is not fixed by replacing the file. Replacing one
needs a documented decision, and `goldens.py --write` refuses to do it without `--rebase`.

## What is here

| For each golden | |
|---|---|
| `<name>.lfac` | The file |
| `<name>.json` | `lfacinfo --json --footer --chapters` of it |
| `<name>.keys` | For protected files only: its keys, one per line, `<key_id hex> <key hex>` |

`SHA256SUMS` lists the SHA-256 of every `.lfac` file.

The keys are test keys. They are here because a protected file cannot be checked without
them.

## The files

| File | What it is for |
|---|---|
| `minimal` | One chapter, no transcript |
| `chapters` | 24 chapters, three levels deep, some off the 20 ms grid |
| `transcript-sentence` | Sentence granularity |
| `transcript-word` | Word granularity |
| `sync-2ed` | Two editions, one with a private locator scheme, and no `TRSC` |
| `protected-title-key` | Scheme 0x01, one key |
| `protected-chapter-keys` | Five keys. Chapter 2 starts at 2001 ms: just after a seek entry's nominal time, and off the grid. Chapter 3 starts at 4010 ms. Chunk encryption elected |
| `protected-subsample` | Scheme 0x02, 16 bytes per packet |
| `chunk-encrypted` | Both `TRSC` and `SYNC` elected |
| `empty-span-chapter` | Three records share a start |
| `large-quantum` | `quantum_ms` 8000 |
| `pause-map` | `FOOT` record 0x06 |
| `cover-and-waveform` | `FOOT` records 0x03 and 0x04, with `META.cover_ref` |
| `exact-length` | Record 0x05, with `total_samples` not a multiple of 48 |
| `no-exact-length` | Record 0x05 omitted, so `duration_ms` governs |
| `chunk-over-1mib` | One encrypted chunk of 1.19 MiB, which crosses a keystream segment |

## What they are made of

Nothing was encoded or compressed to build them, so no libopus or zstd change can alter
them.

- **Audio:** `tests/fixtures/packets/speech-mono.pkts`, made once with libopus 1.6.1.
- **Chunks:** `tests/fixtures/chunks/`, made once with zstd 1.5.7 at level 19
  (python-zstandard 0.25.0).
- **Cover and thumbnail** in `cover-and-waveform`: stand-in bytes. The container does not
  look inside a JPEG.

`tests/gen/goldens.py` holds each file's definition. The nonce is A.6's vector nonce,
`a0a1a2a3a4a5a6a7`.

## Checking them

`tests/gen/test_golden.py` runs with the rest of the suite. It rebuilds every golden with
both writers and compares with the frozen bytes, checks the sums, runs `lfacconform` on
the frozen files, and unprotects the protected ones back to their canonical form.

    cd tests/gen && LFAC_TOOLS_DIR=<build>/tools ../../.venv/bin/python goldens.py --check

