# LFAC tools

Command-line tools for the LFAC long-form audio container. Source, format
specification and documentation: see the project repository.

| Tool | What it does |
|---|---|
| `lfacenc` | Encodes FLAC or WAV sources into an LFAC file from a manifest |
| `lfacdec` | Decodes to WAV, whole or from a time or a list of chapters |
| `lfacinfo` | Prints the header, sections, metadata, chapters and seek lookups |
| `lfacconform` | Checks a file against every conformance rule |
| `lfacpack` | Builds an LFAC file from already-encoded packets and tables |
| `lfacprotect`, `lfacunprotect` | Encrypt or decrypt an existing file |

Each tool prints its options when run without arguments.

## What lfacenc needs

Six of the tools are self-contained. `lfacenc` loads three shared libraries
from the system: libsndfile, libsoxr and libebur128. Install them first.

macOS, with Homebrew:

    brew install libsndfile libsoxr libebur128

Debian or Ubuntu:

    sudo apt-get install libsndfile1 libsoxr0 libebur128-1

The macOS build looks for the libraries where Homebrew puts them. The Linux
build was made on Ubuntu 24.04 and needs a system at least that new.

## Licences

The tools are under the Apache License 2.0: see `LICENSE` and `NOTICE`. They
contain code from libopus, Zstandard, xxHash and tiny-AES-c, whose licence
texts are in `licenses/`. libsndfile and libsoxr are under the LGPL and are
not part of this archive.
