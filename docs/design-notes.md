# Design notes

The specification says what a file is. This page records decisions the implementation had to
make where the specification leaves room, the reasons for them, and what is known not to be
finished. Section references such as A.10 point into
[lfac-addendum-a.md](lfac-addendum-a.md). The rationale for the format itself is in A.16.

## Format decisions

### The record length is 2 bytes

Every audio record is a 2-byte length and a packet (A.10). At 50 packets a second that is 0.8
kbps, about 5% of a 16 kbps file. The same packets in Ogg cost about 0.6 kbps, so an LFAC file
is roughly 1.5% larger than the Ogg Opus file with the same audio.

The fixed-width length buys record boundaries that can be walked without a key and without
parsing Opus. Protection and chapter starts depend on that (A.6, A.11). A varint length would
halve the cost for packets under 128 bytes. That is a format change and is noted in A.17 for a
later version.

### The file carries no key check

`PROT` lists key IDs and no check value, and counter mode decrypts anything. A wrong key with
the right ID produces noise. libopus may refuse such a packet or may decode it. Where chunk
encryption is elected, a wrong key shows up reliably, because the decrypted chunk is not a
zstd frame. For audio alone nothing in the file detects it.

A check value per key slot would change the size of `PROT`, so it is left to a later version.
A.6 says what a client can and cannot detect.

### A ciphertext chunk must not begin with the zstd magic

A checker tells a cleartext chunk from a ciphertext one by its first four bytes (A.8). An
encrypted chunk whose first four bytes happen to equal the zstd magic would be misread. The
writers and `lfacprotect` refuse to write such a file and say why. Protecting again with
another nonce succeeds. The chance is one in about four billion per chunk.

### The priming region is silent up to codec pre-echo

The packager pads the start of the program so the decoder's priming samples fall in silence,
and a decoder does not discard on `pre_skip` (A.10). When a program starts abruptly at full
level, the codec spreads a little of the onset back into the priming record. A.10 allows for
this and lets a packager fade in an abrupt start.

### Header offsets are binding for a reader

When the header's offsets disagree with the section walk, `lfacconform` fails `HDR-OFFSETS`
and carries on from the walk, as A.15 says. The reader library rejects the file. A streaming
client uses those offsets so that it does not have to walk the sections, so they cannot be
advisory.

## Encoder decisions

`lfacenc` is one possible packager. Its choices are not part of the format. The numbers live
in [tools/profile_v0.h](../tools/profile_v0.h). They are starting points checked on a small
amount of material and have not been tuned.

### Bitrates

| Class | Bitrate | Settings |
|---|---|---|
| Narration | 16 kbps | Voice signal hint, super-wideband |
| Mixed speech and music | 28 kbps | |
| Music | 56 kbps | |

The encoder classifies segments from frame energy and zero-crossing rate measured in a first
pass. The classifier is simple and will misjudge some material.

### DTX is off

Opus can stop sending audio in silence and let the decoder synthesize background noise (DTX).
On one long narration recording it saved about 10% of the file. In a small informal listening
test the synthesized background could be heard cutting in and out in most pauses, and never
with DTX off. The profile leaves it off. `lfacenc --dtx` turns it on.

The format stores DTX packets like any other, so a packager that wants the saving can have it.

### No encoder reset at chapter starts

A.10 permits a packager to reset the encoder at a chapter start that falls in a pause, so
that a decoder started there converges at once. With DTX off, measurement on one long
recording showed no faster convergence with a reset than without, and in a small informal
listening test a decode started at a chapter boundary was not told from continuous playback
either way. A reset was audible at one boundary. The profile does not reset.
`--chapter-reset=auto` resets where the boundary is in a pause, and `--chapter-reset=always`
resets everywhere.

### Loudness targets differ for mono and stereo

`lfacenc` normalizes a stereo program toward -18 LUFS and a mono program toward -21 LUFS,
under a -1 dBTP ceiling, with no limiter. `lfacdec --apply-gain` defaults to the same pair.

BS.1770 sums channel energies. A mono program measured as one channel reads 3 LU lower than
the same signal in both channels of a stereo file. Measuring mono as one channel is what the
standard says and what any meter reports, so the stored `i_lufs` is the standard value, and
the 3 LU difference is carried by the target. Played over two speakers, a mono file at -21 and
a stereo file at -18 sound equally loud.

When the ceiling does not leave room for the full gain, the encoder applies what fits and the
program stays quieter than the target.

### A stereo source with identical channels becomes mono

Many narration masters are two-channel files whose channels are sample for sample the same.
`lfacenc` scans a two-channel source first and encodes it as mono when the channels are
exactly identical. Only exact identity counts. Anything less is a judgement about content.

A source that is truly stereo gives a stereo file, with narration segments forced to mono
inside the Opus encoder.

### Pause detection

A 20 ms frame counts as silent when its level is at or below a threshold: the larger of -50
dBFS and the noise floor plus 6 dB, and never above -40 dBFS. The noise floor is the 5th
percentile of frame level over the program. Runs of silent frames of at least 150 ms go into
the pause map.

The -40 dBFS cap exists because a program with no quiet passages has a noise floor equal to
its own level. Without the cap, steady music would be one long pause.

The pause map is computed from signal level and not from packet sizes. Opus enters DTX only
after a sustained run of inactive frames, so packet sizes under-report pauses.

### The seek quantum grows for very long programs

The default quantum is 2 seconds. When the navigation core would pass 2 MiB, `lfacenc` doubles
the quantum until it fits. That happens at around 85 hours with maximal metadata (A.2).

### Other encoder choices

- Resampling uses libsoxr at its highest quality setting. A 48 kHz source is not resampled.
- A source with more than two channels is refused. The format allows 1 or 2, and downmixing
  is a content decision.
- A float source past full scale is read without clipping. Level is the normalization
  stage's job.
- The stored loudness is measured on the decoded output, so it describes what a player gets.
- A silent program gets no gain and no `loudness` key, since its integrated loudness is not
  finite.
- Transcript and sync chunks are compressed at zstd level 19 with a window of at most 8 MiB.
- A transcript span or sync anchor belongs to the chapter in which it starts. A span that
  runs across a chapter boundary stays whole.
- `lfacenc` never lays out container bytes. It writes a packaging input
  ([packaging-input.md](packaging-input.md)) and hands it to the same writer `lfacpack`
  uses.

## Library and tool decisions

- **A cap on sections.** The reader rejects a file with more than 65 535 sections before the
  footer. The footer's section table counts them in 16 bits, so such a file cannot conform,
  and the cap bounds the walk over a file of garbage.
- **Later minor versions.** The reader accepts a minor version above 0 and applies the
  "first section at 0x40" rule to minor 0 only, since the field exists so a later minor can
  grow the header (A.3).
- **Unknown metadata values.** An unknown `META` key's value must be well-formed, untagged
  CBOR. It is carried as its original bytes and is not required to be in deterministic form.
- **Nested metadata objects.** `lfacconform` accepts a `series` or `loudness` map with a
  missing or unknown inner key, as long as the keys present have the right types. The
  packaging-input loader is strict and wants every inner key.
- **CBOR nesting.** Metadata nested more than 64 levels deep is refused.
- **Unknown sync schemes.** The library lists an edition whose locator scheme it does not
  know and marks it as unknown. Skipping it is left to the client, which may know a private
  scheme.
- **A bad chunk is skipped whole.** A chunk that fails a frame, varint or stream check yields
  a status and no data. Other chapters and the other text section stay usable.
- **Two independent writers.** `tests/gen/` contains a second implementation of the writer in
  Python, written from the specification. The tests require both to produce identical bytes
  from the same packaging input and to reject the same bad inputs.
- **Exit statuses.** `lfacconform` returns 0 for conforming, 1 for non-conforming, 4 for
  incomplete and 3 for a usage or I/O error. The other tools return 0 on success, 2 when a
  file or input is rejected and 3 for a usage or I/O error. A rejection is a normal result
  and does not look like a crash.

## Known limitations

- **The listening evidence is thin.** The statements about DTX, resets and quality rest on
  one long single-narrator recording and a small informal listening test. They decided
  defaults. They do not establish general figures. See [benchmarks.md](benchmarks.md).
- **16 kbps is not transparent.** At the default narration rate the encode can be told from
  the source in careful listening. Raise the rate with `--narration-bitrate` if that matters
  more than size.
- **No comparison with HE-AAC.** The benchmark compares against AAC-LC and MP3. HE-AAC at 32
  to 48 kbps is a stronger competitor at those rates and has not been measured.
- **The profile is untuned.** Bitrates, the classifier and the pause thresholds are first
  values.
- **`AUDI-CHAPTER-INDEPENDENT` states no expected figure.** Convergence after a cold start
  varies too widely with the material (A.17). The rule reports and never fails.
- **No key check in the file.** See above.
- **AES is a small portable implementation.** The library uses tiny-AES-c for the block
  cipher. It looks up its S-box in a table indexed by secret data, so it is not constant-time
  and is not hardened against timing or cache side channels. A product that decrypts on a
  device where an attacker can observe either should use the platform's AES.
- **Decoded output is not bit-identical across machines.** libopus float decoding and the
  resampler can differ in the last bits between architectures. The tests compare decodes
  with a tolerance and containers byte for byte.
- **Fuzzing has been short.** The fuzz workflow is set to run each of the six targets for
  four hours a night. So far the targets have only had short local runs, and no long campaign
  has been completed.
- **Memory use in the writer.** The writer holds all transcript and sync chunks in memory
  while it lays out the file. For a book that is a few megabytes.
- **POSIX only.** The tools are built and tested on Linux and macOS. There is no Windows
  build.
- **The library API is not frozen.** Function names and structures may change before version
  1.0 of the implementation. The file format is versioned separately and is 1.0.
- **One program per file.** Header flag bit 2 is reserved for multiple streams and must be
  clear in 1.0.
