# Measurements

This page summarizes what has been measured about LFAC files made by the reference encoder:
size, container overhead, the cost of opening and seeking, speed, and what a listening test
found. Run [bench/run.py](../bench/run.py) to produce the same tables for your own audio
([bench/README.md](../bench/README.md)).

## Scope

Read every number here with its scope in mind.

- The main figures come from **one long recording**: an unabridged single-narrator audiobook
  of 11.1 hours in 20 chapters, mastered as 44.1 kHz FLAC with identical left and right
  channels. Other voices, recordings with music, and other languages may behave differently.
- The listening results come from **a small informal listening test**. They were used to
  choose defaults. They are not a formal subjective evaluation.
- Size comparisons are comparisons of bitrate. They say nothing about whether two codecs
  sound alike at those rates. The listening section is the only evidence on that.
- HE-AAC was not measured. At 32 to 48 kbps it is a stronger competitor than AAC-LC.

## Setup

Every codec was given the same conditioned input: 48 kHz, 16-bit, normalized toward -21 LUFS
(the source is effectively mono) under a -1 dBTP ceiling, with no limiter and no dither.

| Codec | Encoder and settings |
|---|---|
| LFAC | `lfacenc`, profile v0.3, libopus 1.6.1: narration at 16 kbps, DTX off, no encoder resets |
| Ogg Opus | The LFAC packets, unchanged, muxed into Ogg at one page per second |
| AAC-LC | libfdk-aac, CBR, afterburner on, ADTS, no SBR, no PS |
| MP3 | LAME, CBR |

## Size

| Codec | Rate | File size | LFAC at 16 kbps is smaller by |
|---|---|---|---|
| FLAC (source) | 265.8 kbps | 1328 MB | 15.9x |
| LFAC, default profile | 16.75 kbps | 83.7 MB | |
| LFAC, narration at 12 kbps | 13.17 kbps | 65.8 MB | |
| LFAC, narration at 20 kbps | 20.23 kbps | 101.1 MB | |
| LFAC, narration at 24 kbps | 24.10 kbps | 120.4 MB | |
| LFAC, default profile with DTX | 15.12 kbps | 75.5 MB | |
| AAC-LC | 24 kbps | 119.9 MB | 1.4x |
| AAC-LC | 32 kbps | 159.9 MB | 1.9x |
| AAC-LC | 48 kbps | 239.8 MB | 2.9x |
| AAC-LC, MP3 | 64 kbps | 319.7 MB | 3.8x |
| AAC-LC | 96 kbps | 479.6 MB | 5.7x |
| AAC-LC, MP3 | 128 kbps | 639.5 MB | 7.6x |

Sizes are in units of 1 000 000 bytes. The AAC-LC and MP3 rows are bare ADTS and MP3 streams with no
chapters, index or cover, so the comparison slightly favors them.

The LFAC file averages 16.75 kbps and not 16 because the rate includes the container, and
because the short opening chapter, which the encoder classed partly as music, was encoded
at a higher rate. Per chapter the rate ran
from 16.4 to 29.3 kbps, with a median of 16.7.

## What the container costs

| | Bytes | Share of the file |
|---|---|---|
| Opus packets | 79 325 985 | 94.8% |
| Record lengths, header, navigation core, footer | 4 373 015 | 5.2% |
| LFAC file | 83 699 000 | |
| The same packets in Ogg | 82 405 135 | |

The 2-byte record length accounts for 0.8 kbps, as A.10 predicts. Everything else in the
container comes to under 0.1 kbps. The Ogg file is 1.5% smaller. LFAC does not claim to be a
cheaper wrapper than Ogg. The reasons for the fixed-width length are in
[design-notes.md](design-notes.md).

The overhead is a fixed rate, so its share falls as the audio rate rises: 6.7% with narration
at 12 kbps, 3.6% at 24 kbps.

## Opening and seeking

| Measure | Value |
|---|---|
| Bytes to draw the title and chapter list (header, `META`, `CHAP`) | 738 |
| Navigation core: everything ahead of the audio | 240 568 bytes |
| Seek index | 239 816 bytes, exactly the size A.11 predicts for a 2 s quantum |
| Audio bytes read per seek, mean | 2 370 |
| Audio bytes read per seek, maximum | 6 069 |

The file measured had no cover thumbnail. A thumbnail adds its own size, up to 32 KiB, to the
first figure.

"Bytes read per seek" is the audio between the decode-start packet and the requested time:
what a client fetches and throws away so the decoder has converged when playback starts.

## Pauses

The pause map found 15 942 pauses covering 21.4% of the program. The noise floor measured
-58.4 dBFS, which put the pause threshold at -50 dBFS. 12 of the 19 chapter boundaries fell
inside a pause.

## Speed

| Measure | Value |
|---|---|
| Encode | about 59x real time |
| Decode | about 830x real time |
| Decoder peak memory | 2.2 MB |

Single runs on one core of a current laptop. Treat them as orders of magnitude. Encoding at
libopus complexity 10 with a two-pass loudness measurement is the expensive direction.

## Starting at a chapter

`lfacconform` reports, for each chapter, how many packets a decoder started cold at the
chapter's first packet needs before its output matches the continuous decode
(`AUDI-CHAPTER-INDEPENDENT`). A packet counts as converged when the error is 40 dB below the
signal, or when the passage is itself below -50 dBFS.

| Encode | Converged within 2 packets | Within 5 | Within 50 |
|---|---|---|---|
| No resets (default) | 16 of 19 | 17 | 19 |
| Reset where the boundary is in a pause | 15 of 19 | 16 | 19 |
| Reset at every boundary | 15 of 19 | 15 | 19 |

With DTX off, an encoder reset did not speed convergence on this recording. The -40 dB test
is stricter than hearing: see the next section.

A player does not normally start cold at a chapter. In an unprotected file a seek to a
chapter start begins a few packets earlier, through the seek index, and the decoder has
converged by the time the chapter begins.

## Listening

A small informal listening test on excerpts of the same recording. Trials were blinded and
included a hidden copy of the reference. Scores are on a 0 to 100 scale.

### Quality against the source

| Codec | Mean score |
|---|---|
| Hidden reference | 93 |
| MP3, 64 kbps | 100 |
| AAC-LC, 64 kbps | 99 |
| AAC-LC, 32 kbps | 84 |
| LFAC, narration at 24 kbps | 82 |
| LFAC, narration at 16 kbps | 71 |
| AAC-LC, 24 kbps | 20 |
| Low-pass anchor, 3.5 kHz | 10 |

What this supports: at 16 kbps LFAC narration is clearly usable and clearly not transparent.
It sits below AAC-LC at 32 kbps and far above AAC-LC at 24 kbps. At 24 kbps it is close to
AAC-LC at 32 kbps.

The LFAC encodes in this part were made with DTX on, which the next result shows is audible
in pauses. Their scores may understate the current default profile. This part has not been
repeated with DTX off.

### DTX

Passages containing pauses were compared with DTX on and off. With DTX on, the background
noise could be heard cutting in and out in 16 of 19 passages. With DTX off, in none. The
default profile therefore leaves DTX off, at a cost of about 10% in size.

### Encoder resets and chapter starts

- A reset at a chapter boundary was audible as a brief anomaly at 1 of 19 boundaries.
- A cold decode started exactly at a chapter's first packet, with DTX off, was compared with
  continuous playback for encodes with no resets, resets in pauses, and resets everywhere.
  No difference was heard in any of the 57 trials.

Resets brought no audible benefit and one audible defect, so the default profile does not
reset.

### An objective metric that misled

ViSQOL in speech mode scored LFAC at 16 kbps and AAC-LC at 24 kbps about equal (4.29 and 4.27
on its MOS scale). By ear they were far apart, 71 against 20. The benchmark can still run
ViSQOL, but its speech-mode scores were not a reliable guide to these comparisons and are not
reported here.

## What has not been measured

- More than one listener, more than one recording, or a formal test method.
- HE-AAC, xHE-AAC, or Opus in other containers at other frame sizes.
- Material with substantial music, multiple voices, or noisy recordings.
- Decode cost on phones and low-power devices.
- Network behavior: the request counts follow from the layout, but no player was measured
  over a real connection.
