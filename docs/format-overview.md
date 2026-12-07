# The LFAC format in brief

This page describes the file layout in enough detail to read a hex dump or plan a reader. It
is a summary and not the specification. Where the two differ,
[lfac-addendum-a.md](lfac-addendum-a.md) is right. Section references such as A.11 point
into it.

## The shape of a file

An LFAC file is a 64-byte header followed by sections in a fixed order.

```
+--------------------+  offset 0
| header, 64 bytes   |
+--------------------+
| META   metadata    |  \
| PROT   protection  |   |
| CHAP   chapters    |   |  navigation core:
| TRSC   transcript  |   |  everything a player needs before audio,
|        directory   |   |  within the first 2 MiB
| SYNC   sync        |   |
|        directory   |   |
| SEEK   seek index  |  /
+--------------------+
| AUDI   Opus        |  the audio, most of the file
|        packets     |
+--------------------+
| CDAT   transcript  |  only present with TRSC or SYNC
|        and sync    |
|        chunks      |
+--------------------+
| FOOT   footer      |  hashes, exact length, cover art, waveform, pause map
+--------------------+  its last record holds the trailer "LFACEND."
```

`TRSC`, `SYNC` and `CDAT` are optional. Everything else is required.

Integers are little-endian. Every section starts on an 8-byte boundary and is preceded by 16
bytes of framing: a four-character tag, flags, and the body length. A reader that does not
know a tag skips the section by its length, which is how later versions add sections without
breaking old readers (A.2, A.4).

## The header

The header is 64 bytes and is protected by a CRC-32 (A.3). It carries:

- the magic and the format version (1.0),
- the codec (Opus), the channel count (1 or 2) and the pre-skip,
- flags that say whether the file is protected and whether it has a transcript or sync data,
- the program duration in milliseconds,
- the offsets of the seek index, the audio and the footer,
- the nonce used for protection.

A client that already knows it wants to play from a time needs only the header and the seek
index. It does not walk the sections.

## Metadata: `META`

One CBOR map in deterministic form (A.5): title, authors, narrators, language, publisher,
publication date, series, identifiers such as an ISBN, a description, a cover thumbnail of
up to 32 KiB, and the measured loudness of the program (integrated loudness, loudness range
and true peak). Two writers given the same
metadata produce the same bytes. Keys a reader does not know are preserved when a tool
rewrites the file.

Loudness is stored and not baked into playback. A player that wants every book at the same
level applies a gain from the stored values and stays under the true-peak ceiling.

## Chapters: `CHAP`

A table of chapters in time order (A.7). Each record has a start time, a depth for nesting
(parts, chapters, sections), a title, and the number of the seek entry that covers its start.
There is always at least one chapter, and the first starts at 0.

## Audio: `AUDI`

The audio is Opus at 48 kHz, one 20 ms frame per packet (A.10). Each packet is stored as a
record: a 2-byte length, then the packet. Records follow each other with no page structure
and no timestamps. Packet *n* covers the 20 ms that start at *n* x 20 ms, less the pre-skip,
so position is arithmetic.

The 2-byte length costs 0.8 kbps. It buys record boundaries that anyone can walk without a
key and without parsing Opus.

## Seeking: `SEEK`

The seek index has one entry for every `quantum_ms` of the program, 2 seconds by default
(A.11). Entry *i* is 12 bytes. It holds the byte offset, inside `AUDI`, of the packet a
decoder starts from to play time *i* x `quantum_ms`, and that packet's exact timestamp. The
start packet is a few packets earlier than the target, so the decoder has converged by the
time it reaches it. The index costs about 21.6 KB per hour of
audio.

To seek, a client divides the time by the quantum, reads one entry, starts reading audio at
that offset, and discards decoded output up to the requested time. Over HTTP that is one range request for audio, after the index has been
fetched once.

Every entry is fully determined by the packets and the chapter table, so a checker can
recompute the index and compare.

## Text: `TRSC`, `SYNC` and `CDAT`

A file can carry a transcript and any number of sync editions (A.8, A.9, A.12).

- The **transcript** is the spoken text as timed spans, at sentence or word granularity.
- A **sync edition** maps audio time to positions in one particular text edition, for example
  an EPUB identified by its hash. The positions are locators in a scheme the edition names.
  This is what lets a reader app switch between listening and reading at the same place.

Both are cut into one chunk per chapter and compressed with zstd. `TRSC` and `SYNC` in the
navigation core are small directories that say where each chunk is. The chunks themselves
sit in `CDAT`, after the audio, and a client fetches only the chapters it needs.

## Protection: `PROT`

Protection is AES-128 in counter mode over packet payloads (A.6). There are two schemes:
`full` encrypts each whole payload, and `subsample` encrypts a fixed number of bytes of each
packet and leaves the rest, which is cheaper to decrypt and still leaves the audio unusable.

Keys are per title or per chapter. `PROT` lists key IDs, never keys. With per-chapter keys, a
client holding the key for one chapter can play that chapter and nothing else.

The record lengths, the chapter table, the seek index and the metadata are never encrypted.
A server, a cache or a checker can walk the whole structure without a key. Transcript and
sync chunks are encrypted only if the packager elects it.

The file carries no value to check a key against. A wrong key decrypts to noise. Key delivery
and licensing are outside the format.

## The footer: `FOOT`

The footer is a list of tagged records (A.13):

- a table of the sections and an xxHash64 of each, and of the whole file,
- the exact length of the program in samples,
- the full-resolution cover image,
- a waveform overview for drawing a scrubber,
- a pause map: where the silences are, so a player can skip or shorten them, or rewind to a
  sentence start.

The footer has its own hash and ends with a fixed trailer, so a reader can find it from the
end of the file. A footer that fails its checks is ignored as a whole. Nothing a player needs
in order to play lives only in the footer.

## Reading a file

A typical streaming client does this:

1. Fetch the first few kilobytes. Parse the header, `META` and `CHAP`. Draw the screen.
2. Fetch the rest of the navigation core, at most 2 MiB and usually far less. Keep `SEEK`.
3. To play from a time, look up the seek entry and request audio from that offset.
4. If the user opens the text view, read the chunk for the current chapter from `CDAT`.
5. Fetch the footer when idle, for the waveform, the pause map and the cover.

## Writing a file

Every size is known before the first byte is written, so a writer computes the layout first
and then writes front to back with no seeking. The reference writer takes packets and tables
as input and derives everything else: offsets, the seek index, hashes and checksums.

## Conformance

The specification states its requirements as 56 named rules (A.15), each with a severity and
the rules it depends on. `lfacconform` evaluates all of them. See
[conformance.md](conformance.md).
