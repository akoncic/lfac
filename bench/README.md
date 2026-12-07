# Benchmark harness

It tests the paper's falsifiable claims about size, rate, navigation and performance
against a lossless corpus that you supply. `docs/benchmarks.md` has the results of the
project's own run.

    python bench/run.py --corpus <dir of FLAC or WAV> --build build/dev

To treat a folder of tracks as one book, joined in name order, with a chapter wherever the
first group of a pattern changes from one file to the next:

    python bench/run.py --corpus <dir> --build build/dev --as-book \
        --chapter-pattern '(Introduction|Chapter\d+)'

Titles are numbered in the results unless `--names` is given. The encodes of a title run
side by side, `--jobs` at a time.

Results go to `bench/results/`: a CSV of sizes per title and codec, a JSON file with
versions, per-title profile figures and performance, and a generated markdown summary.

## What it does

For every title:

1. **Decode once**, with libsndfile.
2. **Condition once** (`bench_condition`): resample to 48 kHz with libsoxr, normalize under
   the profile's capped rule, write 16-bit PCM. A source whose two channels are sample for
   sample the same is folded to mono first. Every codec is then given this one file. It
   streams, so an 11-hour book needs no more memory than a minute.
3. **Encode:**
   - LFAC, profile-auto, and with the narration bitrate overridden to 12, 16, 20 and 24
     kbps. Also profile-auto with DTX on, for what DTX would save, and with chapter resets
     forced on and off, for the convergence comparison.
   - The packets of each LFAC encode, unchanged, in Ogg (`bench_oggmux`): the container
     control.
   - AAC-LC at 24, 32, 48, 64, 96 and 128 kbps through libfdk-aac (`bench_aac`). The
     three low rates are there to find the rate of equal estimated quality.
   - MP3 at 64 and 128 kbps through the LAME command-line encoder.
4. **Measure:** bytes and kbps, the container's own overhead, record framing, the pause
   fraction from `FOOT` record 0x06, segment classes, cold-open bytes, the `SEEK` size
   against A.11's prediction, bytes read per seek at 20 seeded times, encode and decode
   speed, and decode peak memory.

## Quality

The metric is ViSQOL v3. It builds on Linux, and `bench/visqol` has a Dockerfile that
builds it in a container, which is the way to run it on macOS:

    docker build -t lfac-visqol bench/visqol
    python bench/run.py --corpus <dir> --build build/dev --visqol docker:lfac-visqol

A native binary works too: `--visqol <binary> --visqol-model <dir of model files>`.

For each title the harness takes thirty 10-second excerpts at seeded positions, the same
for every codec, and up to six more inside segments the profile did not class as
narration. LFAC excerpts come through `lfacdec`'s seek path. AAC and MP3 are decoded with
ffmpeg, and their decoder delay is found once per codec by cross-correlation. Each codec
is loudness-matched to the reference with one gain. Narration excerpts are scored in
speech mode at 16 kHz, the others in audio mode at 48 kHz. The two are different models
on different scales: they are reported apart and never pooled.

Scoring is slow: about 2.5 seconds an excerpt through the container, so a title with ten
codec variants takes a quarter of an hour.

These are a model's estimates. No objective metric substitutes for listening tests at
these bitrates.

## What it does not do

- **HE-AAC.** Left out. HE-AAC v1 at 32 to 48 kbps is a stronger
  competitor than AAC-LC at those rates.
- **Seek latency.** The figure reported is the wall time of a whole `lfacdec` process,
  which is mostly start-up. Bytes per seek is the meaningful number.

## Building the helpers

`bench_condition` and `bench_oggmux` build when libsndfile, libsoxr, libebur128 and libogg
are installed. `bench_aac` needs libfdk-aac 2.0.3. Many package managers do not carry it
because of its licence, so build it from source into the build tree:

    mkdir -p build/bench-deps && cd build/bench-deps
    curl -LO https://github.com/mstorsjo/fdk-aac/archive/refs/tags/v2.0.3.tar.gz
    tar xzf v2.0.3.tar.gz
    cmake -S fdk-aac-2.0.3 -B fdk-build -DCMAKE_BUILD_TYPE=Release \
          -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX=$PWD/prefix
    cmake --build fdk-build && cmake --install fdk-build

The tarball's SHA-256 is
`e25671cd96b10bad896aa42ab91a695a9e573395262baed4e4a2ff178d6a3a78`. It is not vendored
and not committed. The FDK licence has its own patent terms: read it before
redistributing anything built with it. Without the library the harness skips AAC.

## AAC settings

They are meant to be what platforms ship, not the best the encoder can do. The names are
those of `aacenc_lib.h` in fdk-aac 2.0.3:

| Parameter | Value |
|---|---|
| `AACENC_AOT` | `AOT_AAC_LC` (2) |
| `AACENC_BITRATEMODE` | 0, CBR |
| `AACENC_BITRATE` | 24 000, 32 000, 48 000, 64 000, 96 000, 128 000 |
| `AACENC_SAMPLERATE` | 48 000 |
| `AACENC_CHANNELMODE` | `MODE_1` for mono, `MODE_2` for stereo |
| `AACENC_CHANNELORDER` | 1, WAV order |
| `AACENC_AFTERBURNER` | 1 |
| `AACENC_TRANSMUX` | `TT_MP4_ADTS` |
| `AACENC_BANDWIDTH`, `AACENC_SBR_MODE` | not set: the encoder's defaults, and no SBR |

## The corpus

No corpus is in the repository: supply your own lossless files. Each run's summary
records every title's sample rate, channels, duration and measured loudness. Source and
content type are not in the files, so state them alongside any result you publish.

A corpus of clean single-narrator masters flatters the profile. So does
a small one.

## Listening test files

`bench/listen.py` builds blinded WAV files for a listening test from one
book: codec quality against a reference, the reset at a chapter
boundary in continuous playback (A.17 item 3), and a chapter opened cold
(A.17 item 2). It writes trial folders, score sheets, instructions and an
answer key.

    python3 bench/listen.py --corpus <book dir> --build build/dev \
        --chapter-pattern '<regex>' --work build/listen-work --out bench/listening

`bench/listening/` is ignored by git: it holds audio from the corpus. The
work directory keeps the conditioned file and the encodes, about 5 GB for
an 11-hour book, so a second run only cuts the excerpts again.
