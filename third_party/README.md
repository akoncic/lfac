# Vendored third-party code

Each library is an unmodified upstream release. Nothing here is edited in place.

| Path | Library | Version | Licence |
|---|---|---|---|
| `tarballs/opus-1.6.1.tar.gz` | libopus | 1.6.1 | BSD-3-Clause (`COPYING` in the tarball) |
| `tarballs/zstd-1.5.7.tar.gz` | zstd | 1.5.7 | BSD-3-Clause or GPL-2.0, at the user's choice (`LICENSE`, `COPYING` in the tarball) |
| `xxhash/xxhash.h` | xxHash, single header | 0.8.3 | BSD-2-Clause (stated in the header) |
| `tiny-aes-c/` | tiny-AES-c | 1.0.0 | The Unlicense, public domain (`unlicense.txt`) |

## Sources and checksums

| File | Source | SHA-256 |
|---|---|---|
| `opus-1.6.1.tar.gz` | https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz | `6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1` |
| `zstd-1.5.7.tar.gz` | https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz | `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3` |
| `xxhash.h` | https://raw.githubusercontent.com/Cyan4973/xxHash/v0.8.3/xxhash.h | `17973c0dc49d9854ca26caa191f0e12f7a424b68858d9a78de3860d959d85e4b` |
| `aes.c` | https://raw.githubusercontent.com/kokke/tiny-AES-c/v1.0.0/aes.c | `8f522e876dda3be2b3076ab738cb72b95301d88d372cac47103cd2e53f3d41f4` |
| `aes.h` | https://raw.githubusercontent.com/kokke/tiny-AES-c/v1.0.0/aes.h | `3568b0bc01692f66a1443638fb7447fb149e60762bc172589bcb2f085a268bb3` |
| `unlicense.txt` | https://raw.githubusercontent.com/kokke/tiny-AES-c/v1.0.0/unlicense.txt | `7e12e5df4bae12cb21581ba157ced20e1986a0508dd10d0e8a4ab9a4cf94e85c` |

The two tarball checksums match the ones their projects publish:
`SHA256SUMS.txt` on downloads.xiph.org for libopus, and `zstd-1.5.7.tar.gz.sha256` on the
zstd release page. xxHash and tiny-AES-c publish no checksums for single files. Theirs are
recorded as downloaded, from a tagged revision.

## How they are built

`CMakeLists.txt` in this directory checks each tarball against its SHA-256 at configure
time, unpacks it into the build tree, and builds it with the upstream CMake files. A tarball
that does not match stops the configure step.

- libopus: static, float build, no programs, no tests.
- zstd: static library only. No dictionary builder, no legacy formats, no threads.
- xxHash: header only. Included by `src/hash_xxh.c` and nowhere else.
- tiny-AES-c: built with its defaults, which select AES-128. Only the single-block ECB call
  is used. Counter mode is built in `liblfac` from A.6's counter block.

The vendored libraries are compiled with `-O2` in Debug builds, and without this project's
warning set or sanitizer flags.

## Libraries that are not vendored

`lfacenc` links three audio libraries that are installed on the machine and not kept here.
`liblfac` and every other tool build without them.

| Library | Version used | Licence | Used for |
|---|---|---|---|
| libsndfile | 1.2.2 | LGPL-2.1-or-later | Reading FLAC and WAV |
| libsoxr | 0.1.3 | LGPL-2.1-or-later | Resampling to 48 kHz |
| libebur128 | 1.2.6 | MIT | BS.1770 loudness, loudness range and true peak |

Install them with `brew install libsndfile libsoxr libebur128`, or
`apt-get install libsndfile1-dev libsoxr-dev libebur128-dev`. Versions are not
pinned by the build: `lfacenc` prints the ones it ran with in every report. If CMake does not find them, `lfacenc` is not built and the encoder tests are skipped.

libsndfile brings its own copy of libopus as a shared library. `lfacenc` encodes with the
pinned static 1.6.1 in `tarballs/`, and its report names the version it used.

## Used by the fuzz targets and the benchmark only

None of these is vendored, and nothing in the format's own tools links them.

| What | Version used | For |
|---|---|---|
| Homebrew LLVM | 23.1.6 | libFuzzer on macOS (`tests/fuzz/README.md`). Apple's clang does not ship it |
| libfdk-aac | 2.0.3, built from source | The benchmark's AAC-LC encoder (`bench/README.md`). Homebrew disabled its formula. The FDK licence has its own patent terms |
| libogg | 1.3.6 | The benchmark's Ogg container control |
| LAME | 4.0 (the version its command prints) | The benchmark's MP3 encoder |
