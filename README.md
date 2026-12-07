# LFAC

LFAC is a file format for long-form spoken audio: audiobooks, lectures, podcasts with
chapters. One file holds the Opus audio, the chapter table, a seek index, the metadata, and
optionally a transcript, text-to-audio sync data and content protection.

This repository is the reference implementation: a C11 library, seven command-line tools, a
conformance checker and the test suite. The format itself is specified in
[docs/lfac-addendum-a.md](docs/lfac-addendum-a.md).

## Why another container

Opus encodes narration well at 12 to 24 kbps, a fraction of the rate audiobooks usually ship
at. The containers Opus normally travels in were built for music tracks and live streams. LFAC
is built for one program that runs for hours:

- **Open fast.** A client draws the title and chapter list from the start of the file: 738
  bytes for an 11-hour book with 20 chapters and no cover thumbnail. Everything a player
  needs before audio sits ahead of the audio, within a fixed 2 MiB bound.
- **Seek in one request.** The seek index maps a time to a byte offset by arithmetic. A
  player on an HTTP range connection reads the index once and then fetches exactly the audio
  it wants.
- **Chapters are first class.** Nested chapters, each tied to a seek entry.
- **Text travels with the audio.** An optional transcript and one or more sync editions map
  a playback time to a position in a text, per chapter, compressed with zstd.
- **Protection without hiding the structure.** AES-128-CTR over packet payloads, with keys
  per title or per chapter. Record boundaries, chapters and the index stay readable without
  a key.
- **Checkable.** The format states 56 conformance rules. `lfacconform` evaluates every one
  and names the rule a file breaks.

Read [docs/format-overview.md](docs/format-overview.md) for a ten-minute tour, and
[docs/lfac-paper.md](docs/lfac-paper.md) for the motivation and the design goals.

## What it does not claim

At 16 kbps, narration encoded by the reference profile is about a quarter the size of the
same audio as 64 kbps AAC-LC or MP3. It is not transparent at that rate: in careful listening
it can be told from the source. The measurements behind these statements, and their limits,
are in [docs/benchmarks.md](docs/benchmarks.md).

## Status

Format version 1.0. Implementation version 0.1.0. The library API may still change before
1.0 of the implementation. Known gaps are listed in
[docs/design-notes.md](docs/design-notes.md#known-limitations).

## Build

You need CMake 3.20 or later, Ninja or Make, and a C11 compiler (GCC or Clang). The code is
POSIX C and is built and tested on Linux and macOS, x86_64 and arm64. Windows is not
supported.

```bash
cmake --preset dev
```

```bash
cmake --build --preset dev
```

libopus, zstd, xxHash and tiny-AES-c are vendored in `third_party/` and built from source,
so the library and five of the tools need nothing else.

`lfacenc` reads and conditions source audio, and for that it links three libraries from the
system. Without them everything else still builds, and `lfacenc` is skipped.

```bash
brew install libsndfile libsoxr libebur128
```

```bash
sudo apt-get install libsndfile1-dev libsoxr-dev libebur128-dev
```

### Tests

The tests are Python `unittest` modules that drive the C binaries and compare them with an
independent Python implementation of the format in `tests/gen/`. They need Python 3.11 or
later and the pinned packages:

```bash
python3 -m venv .venv && .venv/bin/python -m pip install --require-hashes -r tests/gen/requirements.txt
```

```bash
ctest --preset dev
```

The `asan` preset builds and runs the same tests under AddressSanitizer and
UndefinedBehaviorSanitizer. The `fuzz` preset builds the libFuzzer targets described in
[tests/fuzz/README.md](tests/fuzz/README.md).

## Tools

| Tool | What it does |
|---|---|
| `lfacenc` | Encodes FLAC or WAV sources into an LFAC file from a manifest: resampling, loudness normalization, Opus encoding, chapters, pause map |
| `lfacdec` | Decodes to WAV, whole or from a time or a list of chapters, with optional loudness gain |
| `lfacinfo` | Prints the header, sections, metadata, chapters, seek lookups and text positions, as text or JSON |
| `lfacconform` | Checks a file against every conformance rule and reports each result |
| `lfacpack` | Builds an LFAC file from already-encoded packets and prepared tables (the packaging input, [docs/packaging-input.md](docs/packaging-input.md)) |
| `lfacprotect`, `lfacunprotect` | Encrypt or decrypt the audio and elected text chunks of an existing file |

Each tool prints its options when run without arguments.

### A short session

Encode a book described by a manifest, check it, look at it, and decode one chapter:

```bash
build/dev/tools/lfacenc --manifest book/manifest.json -o book.lfac
```

```bash
build/dev/tools/lfacconform book.lfac
```

```bash
build/dev/tools/lfacinfo --chapters book.lfac
```

```bash
build/dev/tools/lfacdec --chapters 3 book.lfac chapter3.wav
```

The manifest format is described at the top of [tools/lfacenc.c](tools/lfacenc.c), and
`tests/gen/` holds working examples.

## Library

`liblfac` is a static library with no global state. The public headers are in
`include/lfac/`:

| Header | Contents |
|---|---|
| `lfac.h` | Status codes and format version |
| `lfac_read.h` | Open a file through a byte-source callback, walk sections, look up chapters and seek points, iterate packets |
| `lfac_write.h` | Write a file from packets and tables. The writer computes layout, offsets and checksums, and refuses input that would not conform |
| `lfac_meta.h` | Metadata (the `META` section) |
| `lfac_text.h` | Transcript and sync chunks, time-to-text translation |
| `lfac_protect.h` | Protection: key slots, the counter block, encrypting and decrypting payloads |

The library does not decode Opus. It hands out packets, and the caller feeds them to
libopus, as `lfacdec` does.

The API reference is generated with Doxygen and published from the `docs` workflow. To build
it locally, run `doxygen` in the repository root and open `build/doxygen/html/index.html`.

## Documentation

| Document | For |
|---|---|
| [docs/format-overview.md](docs/format-overview.md) | A short description of the file layout |
| [docs/lfac-addendum-a.md](docs/lfac-addendum-a.md) | The specification: byte layout, every field, every rule |
| [docs/lfac-paper.md](docs/lfac-paper.md) | Motivation, goals and comparison with existing containers |
| [docs/conformance.md](docs/conformance.md) | Using `lfacconform`, and an index of the rules |
| [docs/design-notes.md](docs/design-notes.md) | Decisions made while implementing, the reasons, and known limitations |
| [docs/benchmarks.md](docs/benchmarks.md) | Size, overhead, seek cost, speed and listening results |
| [docs/packaging-input.md](docs/packaging-input.md) | The directory format `lfacpack` reads |
| [bench/README.md](bench/README.md) | Running the benchmark on your own audio |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security problems privately, as
[SECURITY.md](SECURITY.md) describes.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

The vendored libraries keep their own licences, listed in
[third_party/README.md](third_party/README.md). `lfacenc` links libsndfile and libsoxr,
which are LGPL-2.1-or-later, as shared libraries. Release archives do not contain them.

Opus is covered by royalty-free patent licences from its contributors. This project makes no
statement about patents beyond the grant in the Apache licence.
