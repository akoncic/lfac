# Opus packet fixtures

Real Opus packets, checked in so that tests about the container do not depend on an encoder.
Each file is an `AUDI` body: a run of records, each a u16 little-endian
`plen` followed by `plen` payload bytes (A.10).

**These files are not rebuilt by the test suite.** Encoder output depends on the libopus
version and on the floating-point behavior of the machine that ran it. Regenerating them
changes every test that compares decoded audio, so do it only on purpose.

## The files

| File | Channels | Records | DTX records | Bytes | `pre_skip` | `total_samples` | `duration_ms` |
|---|---|---|---|---|---|---|---|
| `speech-mono.pkts` | 1 | 627 | 32 | 23 831 | 960 | 600 973 | 12 521 |
| `speech-stereo.pkts` | 2 | 151 | 0 | 10 746 | 960 | 144 960 | 3 020 |

SHA-256:

```
b8f07e9b2f2a5f63d5ea7fa382a965a5b41f6e6e734c3a66d8e5e9049f481483  speech-mono.pkts
0a0875d91e218e094fc75443ebc732023b6f9b434a98aff7e3a4859a42130f18  speech-stereo.pkts
```

## How they were made

With `tests/tools/mkpackets.c` built against the vendored
libopus 1.6.1 (float build):

```bash
build/dev/tests/tools/mkpackets mono 600013 tests/fixtures/packets/speech-mono.pkts
```

```bash
build/dev/tests/tools/mkpackets stereo 144000 tests/fixtures/packets/speech-stereo.pkts
```

The second argument is the number of source samples at 48 kHz. 600 013 is deliberately not
a multiple of 48, so `total_samples` does not land on a millisecond.

## What is in them

A synthetic, speech-like signal: a pitched source with a wandering fundamental, moving
formant-like emphases, breath noise, a syllable-rate envelope, and a pause of room tone at
the end of each 2.3 s phrase. Every third pause is 750 ms, long enough for DTX to engage,
which is where the 32 one-byte records in the mono file come from. The signal is not
periodic, which the seek position test needs.

It is not speech and nothing here says anything about speech quality.

Encoder settings: `OPUS_APPLICATION_VOIP`, 20 ms frames, unconstrained VBR at 16 kbps mono
or 28 kbps stereo, complexity 10, `OPUS_SIGNAL_VOICE`, bandwidth capped at super-wideband,
DTX on. `OPUS_GET_LOOKAHEAD` returned 312, so 648 samples of digital silence were prepended
and `pre_skip` is 960: one record (A.10).

## Known property

The program starts at full level with no fade-in. The codec spreads that onset a little way
back, so the last 2 ms or so of the priming record are not silent. A reader
must not assume that region is silent.
