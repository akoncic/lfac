# Addendum A: LFAC Normative File Reference

*Companion to "LFAC: A Container Format and Delivery Architecture for Long-Form Spoken Audio." This addendum specifies the on-disk format at byte-offset level. Where the main paper's prose and this addendum differ, this addendum is normative. It corresponds to format version 1.0. Sections A.16 (design rationale) and A.17 (open questions) are not normative.*

---

## A.1 Conventions

All multi-byte integers are unsigned little-endian unless marked `s` (signed). Types are written `u8/u16/u32/u64/s16`. `varint` means a LEB128 unsigned variable-length integer. Varints appear only inside compressed chunk bodies.

**Varint bounds (normative).** Every varint encodes a value below 2³², in at most 5 bytes, in shortest form. Shortest form means the final byte is not 0x00, unless the whole encoding is the single byte 0x00. A chunk's `raw_len` is a u32 (A.8), so no length, offset or delta inside a chunk can legitimately reach 2³². A reader must reject a varint that breaks any of these three conditions, and must check every decoded length against the bytes remaining in the chunk. A chunk that fails is skipped (A.15).

All offsets are absolute byte positions from the start of the file, with one exception. `SEEK`'s `pkt_off` is relative to the first byte of the `AUDI` section body (A.11). That is what lets the seek index survive the protection pass unchanged.

Every section begins on an 8-byte boundary. The space between the end of a section body and the next boundary is zero-padded. Pad bytes are excluded from the section's declared body length and included in checksum coverage.

Strings are UTF-8 without BOM and without NUL termination, and always length-prefixed. Reserved fields must be written as zero and ignored on read.

**CRC-32.** The `crc32` field at header offset 0x3C is CRC-32/ISO-HDLC: polynomial 0x04C11DB7, reflected input and output, initial value 0xFFFFFFFF, final XOR 0xFFFFFFFF. This is the variant zlib's `crc32()` implements. Its check value over the nine ASCII bytes `123456789` is 0xCBF43926. It is stored as a u32 in the file's little-endian byte order.

Naming the polynomial alone is not enough. CRC-32/ISO-HDLC, CRC-32/BZIP2 and CRC-32/MPEG-2 all share 0x04C11DB7. They disagree on reflection and final XOR, and they produce different values over the same 60 header bytes.

**xxHash64.** Every xxHash64 in this addendum is computed with **seed 0**. That covers `FOOT` record 0x02's whole-file and per-section values (A.13) and `META.cover_ref.hash` (A.5). The seed is a mandatory argument to the reference implementation and has no default. Check values: `XXH64("", 0)` = 0xEF46DB3751D8E999; `XXH64("123456789", 0)` = 0x8CB841DB40E6AE83. (With seed 1 the second value would be 0x1A4CC2C9E8079790.)

**Hash byte order.** `FOOT` record 0x02's values are u64 integer fields. They are stored little-endian per the general rule above. `META.cover_ref.hash` is a CBOR byte string. It is stored in xxHash's canonical big-endian form, as `XXH64_canonicalFromHash()` produces it: the 8 bytes of `XXH64("123456789", 0)` are `8C B8 41 DB 40 E6 AE 83`. `SYNC.content_hash` (A.9) is stored as the 32 bytes FIPS 180-4 emits, in that order. The principle: integer fields take the file's byte order, and byte strings take their algorithm's canonical order.

**A terminology refinement over the main paper.** The paper's prose says the key ID is stored "in the header." Normatively, the fixed 64-byte header holds only the encryption *nonce*. Key IDs and the protection scheme parameters live in the `PROT` section (A.6), which lies within the navigation core (A.2). Read the paper's "header" as "navigation-core cleartext region."

## A.2 File-level layout

A conforming file is the fixed header followed by a sequence of sections in this order. Optional sections are simply absent.

| # | Section | Tag | Presence |
|---|---------|-----|----------|
| - | Fixed header | - | Required, offset 0x00, 64 bytes |
| 1 | Metadata | `META` | Required |
| 2 | Protection | `PROT` | Required; key fields zeroed when header flag bit 0 clear (A.6) |
| 3 | Chapter table | `CHAP` | Required (minimum one chapter) |
| 4 | Transcript index | `TRSC` | Optional (header flag bit 1); directory only, see A.8 |
| 5 | Sync map | `SYNC` | Optional (header flag bit 3); directory only, see A.9 |
| 6 | Seek index | `SEEK` | Required |
| 7 | Audio payload | `AUDI` | Required |
| 8 | Chunk data | `CDAT` | Required iff `TRSC` or `SYNC` present |
| 9 | Footer | `FOOT` | Required (last bytes of file) |

Sections 1-6 are the **navigation core**. More exactly, the core is everything before `AUDI`, which includes any unrecognized section placed there (see below). It must fit within the first 2 MiB of the file: **`payload_off` ≤ 2 097 152**.

Transcript and sync chunk *bodies* live in the tail-of-file `CDAT` section. The core therefore holds only fixed-size structures and per-chapter directories. The seek index dominates its size, at ~21.6 KB per hour of program at the default quantum (A.11).

In concrete terms:

- A 60-hour epic plus a maximally sized `META` (256 KiB) totals ~1.5 MiB, inside the bound.
- Around the ~85-hour mark, the default-quantum index plus maximal metadata reaches the bound. At that point writers raise `quantum_ms`. Doubling it halves the index.

The quantum is a writer knob so that the core bound never binds in practice.

`TRSC` and `SYNC` in the core are pure directories, at 16 bytes per chapter per edition. The compressed chunk bodies they address live in `CDAT`, after the payload, and are unbounded.

Nothing in the client model changes. Clients always fetched chunks selectively, by ranged reads against directory-supplied offsets. Whether those ranges land before or after the payload is invisible to HTTP and to local-file access. The one behavioral difference is favorable: progressive full-file downloads reach audio bytes sooner.

**Unrecognized sections (normative).** Readers must skip sections with unrecognized tags using the declared length. Such a section may appear anywhere after `META` and before `FOOT`. One placed before `AUDI` is part of the navigation core and counts against the 2 MiB bound. `FOOT` records 0x01 and 0x02 list it like any other section (A.13). A version 1.0 writer must not emit a section this addendum does not define.

**Flag/section consistency (normative).** Header flag bit 1 is set **iff** `TRSC` is present. Bit 3 is set **iff** `SYNC` is present. `CDAT` is present **iff** bit 1 or bit 3 is set. This mirrors the bit 0 / `PROT.scheme` rule in A.6.

It is also the whole reason the bits exist. A client that has read only the 64-byte header knows which optional sections to expect, and so knows what its first ranged read should cover (§4.1 of the main paper).

Writers must keep the flags and sections consistent. Where a reader finds them inconsistent, the section walk is authoritative: the sections actually present are the sections present. The reader reports the defect and does not trust the flags.

Version 1.0 defines no multi-stream layout. Header flag bit 2 is reserved for that purpose. §4.3 of the main paper sketches the forward path: a stream-table section plus additional payload sections under new tags, skippable by 1.0 readers. Writers must leave bit 2 clear. A file with it set does not conform to this addendum.

## A.3 Fixed header (offset 0x00, 64 bytes)

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| 0x00 | 4 | bytes | `magic` | ASCII `LFAC` (0x4C 0x46 0x41 0x43) |
| 0x04 | 1 | u8 | `version_major` | 1. Readers reject unknown majors |
| 0x05 | 1 | u8 | `version_minor` | 0. Minors are backward-compatible |
| 0x06 | 2 | u16 | `flags` | Bit 0: payload encrypted. Bit 1: transcript present. Bit 2: reserved for multi-stream, must be 0 in version 1.0 (A.2). Bit 3: sync map present. Bits 4-15 reserved |
| 0x08 | 1 | u8 | `codec_id` | 0x01 = Opus under the Section 3 profile. Others reserved |
| 0x09 | 1 | u8 | `channels` | 1 or 2 |
| 0x0A | 2 | u16 | `pre_skip` | Decoder priming samples at 48 kHz (Opus convention). **Must be a multiple of 960**, a whole number of 20 ms records; see A.10 |
| 0x0C | 8 | u64 | `duration_ms` | Total program duration |
| 0x14 | 8 | u64 | `seek_index_off` | Absolute offset of the `SEEK` section header |
| 0x1C | 8 | u64 | `payload_off` | Absolute offset of the `AUDI` section header |
| 0x24 | 8 | u64 | `footer_off` | Absolute offset of the `FOOT` section header |
| 0x2C | 8 | u64 | `first_section_off` | Absolute offset of the first section (`META`). **Must be 0x40 in version 1.0.** The field exists so that a later minor version can grow the fixed header |
| 0x34 | 8 | bytes | `enc_nonce` | Per-file CTR nonce; zero when flag bit 0 clear |
| 0x3C | 4 | u32 | `crc32` | CRC-32/ISO-HDLC over bytes 0x00-0x3B. This is the zlib variant, pinned by check value in A.1. Naming the polynomial alone is not sufficient |

Rationale for the four offsets: `seek_index_off`, `payload_off`, and `footer_off` are the three structures a resuming client needs immediately. `first_section_off` lets a future minor version grow the fixed header without breaking section discovery.

## A.4 Section framing (16 bytes preceding every section body)

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 4 | bytes | `tag` | Four ASCII characters (`META`, `PROT`, ...) |
| +0x04 | 4 | u32 | `sflags` | Bit 0: reserved for whole-section compression, must be 0 in version 1.0. Bit 1: chunk bodies encrypted (permitted only for `TRSC`/`SYNC`, see A.8/A.9). Bits 2-31 reserved |
| +0x08 | 8 | u64 | `body_len` | Byte length of the body, excluding this framing and excluding alignment padding |

Section offsets in the header and footer point at the framing, not the body.

Version 1.0 defines no whole-section compression. `sflags` bit 0 is reserved for it, and writers must leave it clear on every section. Three reasons. `AUDI`, `SEEK` and `CDAT` must stay byte-addressable. A compressed `PROT` could not be protected in place, and a compressed `FOOT` could not be found from the end of the file. And a writer's choice to compress would make two conforming writers produce different bytes from the same input. A reader that meets the bit set cannot read that section. It skips an optional section and rejects the file for any other.

## A.5 `META`: metadata block

Body: a single CBOR map, encoded under **RFC 8949 §4.2.1 core deterministic encoding**. That means definite-length everywhere, shortest-form integers and string heads, no tags, and map keys sorted in the bytewise lexicographic order of their encoded forms. There is exactly one deviation:

- **D1.** Every floating-point value is encoded as IEEE 754 binary64 (major type 7, additional information 27), whatever its value. The floats are `series.index`, `loudness.i_lufs`, `loudness.lra`, `loudness.tp_dbfs`, `speed_hint.min`, and `speed_hint.max`. This removes the half/single/double selection rule, which is the part of §4.2.1 a hand-written encoder most often gets wrong.

D1 is non-shortest-form. `META` is therefore not strictly RFC 8949 deterministic and must not be validated as such. It is deterministic in the sense that matters: two writers given the same metadata emit identical bytes, and no field needs backpatching after the section is serialized.

Body length cap: 262 144 bytes (256 KiB), measured over the encoded body.

The recognized keys are text-string keys. Unknown keys are preserved and ignored. "Preserved" binds a tool that reads and rewrites a `META` block: it must re-emit each unknown key's original encoded bytes in the sort position its key demands. A reader that does not rewrite has no obligation beyond skipping them.

| Key | CBOR type | Content |
|-----|-----------|---------|
| `title`, `subtitle` | tstr | - |
| `authors`, `narrators` | array of tstr | Ordered |
| `publisher`, `language` | tstr | Language as BCP-47 |
| `ids` | map | e.g. `isbn`, `asin`, platform IDs, each mapped to a tstr |
| `pubdate` | tstr | ISO 8601 date |
| `series` | map | `name` tstr, `index` float |
| `description` | tstr | Plain text or CommonMark |
| `cover_thumb` | bstr | JPEG, ≤ 32 768 bytes |
| `cover_ref` | map | `len` u64, `hash` bstr(8, xxHash64 canonical). Describes the full-resolution art carried in `FOOT` record 0x04 (A.13). No offset: the art is located by parsing `FOOT` from `footer_off`, which a client wanting the art is already reading. `hash` identifies the art independently of its position, and is what a client checks after fetching it. A.13's whole-file checksum stops at `footer_off`, but the end record's footer hash covers the art as stored |
| `loudness` | map | `i_lufs` float, `lra` float, `tp_dbfs` float (BS.1770) |
| `speed_hint` | map | `min` float, `max` float |

**Loudness semantics (normative).** `loudness.i_lufs`, `lra` and `tp_dbfs` describe the **decoded output of the file as shipped**. They are measured over the final encode, after whatever gain normalization the packager applied (§3 and §6.3 of the main paper). A client that computes playback gain as `target − i_lufs` therefore does not double-correct.

**Channel count (normative).** The three values are ITU-R BS.1770 measurements of the stream as coded. A mono program is measured as one channel. It is not measured as if it were played from two speakers. BS.1770 sums channel energies, so a mono program reads 3.01 LU lower than the same sound carried in both channels of a stereo file, and a client that sends mono to two speakers plays it 3 LU louder than its `i_lufs` says. A client that wants mono and stereo titles to play equally loud uses a target 3 LU lower for a file whose `channels` is 1. The §3 profile normalizes a mono program toward −21 LUFS and a stereo program toward −18 LUFS for the same reason. Measuring this way keeps `i_lufs` equal to what any BS.1770 meter reports for the decoded file.

`tp_dbfs` is the headroom bound for a boost. A client raising level must not let `tp_dbfs + gain` exceed its true-peak ceiling. This lets a client normalize without analyzing audio at play time (§3), and it is the reason the file carries true peak at all. A ceiling below 0 dBTP is advisable, because a lossy decode can overshoot the encoder-side true peak slightly.

The playback **target** is a client policy. It is not a property of the file. The same bytes are wanted at different levels in different listening contexts, so the file supplies the measurement and the client supplies the target. This addendum therefore does not define one. §3's −18 LUFS is a *production* target for narration, not a playback target. `lra` is informational and plays no part in gain.

## A.6 `PROT`: protection parameters

Always present. Body:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 1 | u8 | `scheme` | 0x00 = none (unprotected; key slots reserved). 0x01 = AES-128-CTR, full packet. 0x02 = AES-128-CTR, subsample |
| +0x01 | 1 | u8 | `key_granularity` | 0x00 = one key per title. 0x01 = one key per chapter |
| +0x02 | 2 | u16 | `subsample_enc_len` | Scheme 0x02 only: bytes encrypted from the start of each packet payload, minimum 16. A packet with `plen` below this is encrypted in full, i.e. min(`plen`, `subsample_enc_len`) bytes. 0 when scheme 0x00 or 0x01 |
| +0x04 | 2 | u16 | `key_count` | 1 when granularity 0x00; must equal `CHAP.chapter_count` when granularity 0x01 (which therefore must not exceed 65 535) |
| +0x06 | 2 | - | reserved | Zero |
| +0x08 | 16×n | bytes | `key_ids[key_count]` | 16-byte key IDs; when per-chapter, index *k* protects the packet range defined under "Per-chapter key spans" below |

**Scheme/flag consistency (normative).** `scheme` is 0x00 iff header flag bit 0 is clear. When it is 0x00, `enc_nonce`, `subsample_enc_len`, and every entry of `key_ids` must be zero. `key_granularity` and `key_count` still declare the slot shape, so the section is sized identically to its protected counterpart.

**No key check (informative).** This section carries key IDs and nothing that verifies a key. CTR decryption succeeds with any key, so a key that has the right ID and the wrong bytes yields noise, not an error. A decoder may or may not notice: libopus refuses some noise packets and decodes others. Where chunk encryption is in effect (A.8), a client can detect a wrong key from a chunk that does not begin with the zstd frame magic after decryption. For audio alone there is no such test in version 1.0. A key check value per slot would change the size of this section and is left to a later version.

**The protection pass (normative).** Protection (§6.5 of the main paper) is a strictly in-place pass. It performs the steps below in this order. The order matters because each step feeds the checksums of a later one.

1. Set header flag bit 0 and write `enc_nonce` at 0x34.
2. Fill this section: `scheme`, `subsample_enc_len` (scheme 0x02 only), and every entry of `key_ids`. `key_granularity` and `key_count` are **not** touched.
3. Recompute the header `crc32` over bytes 0x00-0x3B.
4. Encrypt each `AUDI` packet payload in place under the counter construction below. Length prefixes are untouched. Record boundaries stay traversable without a key, which A.11's chapter-jump walk depends on.
5. For each of `TRSC` and `SYNC` whose `sflags` bit 1 is set, encrypt that section's chunk bodies in `CDAT` under the A.8 construction: exactly `comp_len` bytes at each descriptor's `chunk_off`. The 8-byte alignment padding between chunks (A.12) is **not** encrypted.
6. Recompute `FOOT` record 0x02 (A.13): the whole-file xxHash64 over bytes 0x00 to `footer_off`−1, and the per-section xxHash64 for every section whose bytes changed. That is `PROT` and `AUDI` always, plus `CDAT` when step 5 applied.
7. Recompute the end record 0x00's footer hash (A.13). It covers record 0x02, which step 6 just rewrote, so it is computed after step 6 and last of all.

No offset changes and no byte moves. No bytes are altered outside `PROT`, `AUDI`, `CDAT`, the fixed header, `FOOT` record 0x02 and the footer hash in `FOOT`'s end record. The navigation core is untouched apart from `PROT` itself.

Removal is the exact inverse and needs no out-of-band information. The chunk-encryption election is recorded in the file by `sflags` bit 1, written at packaging time (A.8). `protect` then `unprotect` reproduces the canonical byte for byte. `unprotect` then `protect` reproduces the protected file given the same nonce and keys.

The one protection decision that requires re-packaging is a change of `key_granularity`, which resizes this section.

**Per-chapter key spans (normative).** Under per-chapter granularity (0x01), `key_ids[k]` protects audio packets whose sequence number *s* satisfies `P(k) ≤ s < P(k+1)`, where `P(k) = ⌊start_ms`ₖ` / 20⌋` and `P(chapter_count)` is the total record count of `AUDI`.

The packet straddling `start_ms`ₖ carries the tail of chapter *k*−1 and the opening of chapter *k*. It belongs to chapter *k*. It cannot belong to both, and chapter *k* is the reading that lets a chapter-scoped licensee render its own opening. The loss to chapter *k*−1 is under 20 ms of audio, heard as the run-out into the next chapter.

Defining the span in packets, and not in chapter time, is what makes per-chapter licensing implementable. A span defined as [`start_ms`ₖ, `start_ms`ₖ₊₁) would leave a chapter-scoped licensee unable to decrypt either its own pre-roll (A.11) or the packet containing its own first milliseconds, since A.7 keeps chapter starts off the 20 ms grid.

`P` is non-decreasing because A.7 orders chapter records by `start_ms`. `P(k) == P(k+1)` is permitted. It means `key_ids[k]` protects no audio packets. This is the case of a parent chapter that shares its start with its first child (A.7), or of two chapters inside one 20 ms packet. `key_ids[k]` is still present and is still the key for chapter *k*'s transcript and sync chunks (A.8).

A decryptor playing sequentially **must re-select the key at each `P(k)` boundary**. Selecting a key once per seek is incorrect across chapter boundaries.

**Counter-block construction (normative).** The AES-CTR counter block for AES block *j* of the packet with payload sequence number *s* (A.10) is the 16-byte value `enc_nonce (8 bytes) ‖ s as u48 big-endian (6 bytes) ‖ j as u16 big-endian (2 bytes)`.

Audio sequence numbers are capped below 2⁴⁷ (A.10). That is still over 89 000 years of 20 ms audio. The upper half of the sequence space is reserved for chunk keystream domains (A.8). Under subsample scheme 0x02, only the first min(`plen`, `subsample_enc_len`) bytes of the payload are encrypted. Any remainder is cleartext.

**The counter block is a concatenation of three independent fields. It is not a single 128-bit integer.** Implementations must not propagate a carry out of `j` into the sequence field.

- For `AUDI` the question does not arise. `plen` ≤ 65 535 (A.10) bounds `j` at 4 095.
- For `CDAT` chunks, one sequence value covers a whole chunk. The segmentation rule in A.8 bounds `j` at 65 535, and the implementation must re-derive and reload the whole counter block at each 1 MiB segment boundary.

This trap deserves a name. General-purpose AES-CTR primitives increment the entire 16-byte block as one big-endian integer. That includes OpenSSL's `EVP_aes_128_ctr`, mbedTLS's `mbedtls_aes_crypt_ctr`, and every hardware CTR path. They will therefore carry `j` into the sequence field automatically. A conforming implementation must do one of two things: call such a primitive once per segment with a freshly constructed counter block, or generate the keystream by explicit per-block ECB encryption of the constructed counter.

**Known-answer vector, audio (normative).** Key `00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F`. `enc_nonce` `A0 A1 A2 A3 A4 A5 A6 A7`. Packet sequence number *s* = 593 096 (0x090CC8). Payload of 40 bytes, `00 01 02` through `27`, under scheme 0x01.

```
counter block j=0   A0 A1 A2 A3 A4 A5 A6 A7  00 00 00 09 0C C8  00 00
counter block j=1   A0 A1 A2 A3 A4 A5 A6 A7  00 00 00 09 0C C8  00 01
counter block j=2   A0 A1 A2 A3 A4 A5 A6 A7  00 00 00 09 0C C8  00 02

ciphertext          98 B2 1F 94 DF EE 8A DB 06 D7 CD B5 3D 16 1A 3E
                    28 EF A7 7D DC 60 DB A1 89 86 32 CB 2C 88 FF 87
                    86 32 3B FF CB AC F9 7A
```

Under scheme 0x02 with `subsample_enc_len` 16, the first 16 bytes are the same and the remaining 24 stay cleartext. An implementation that produces this ciphertext has the field order, the byte order of *s* and *j*, and the per-packet restart of *j* right. A round-trip test proves none of those, because a construction that is wrong in the same way in both directions still round-trips.

## A.7 `CHAP`: chapter table

Body:

| Offset | Size | Type | Field |
|--------|------|------|-------|
| +0x00 | 4 | u32 | `chapter_count` |
| +0x04 | - | - | `chapter_count` records, packed |

Each chapter record:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 8 | u64 | `start_ms` | Exact chapter start time |
| +0x08 | 4 | u32 | `seek_entry` | Must equal ⌊`start_ms` / `quantum_ms`⌋, the seek entry covering the chapter start |
| +0x0C | 1 | u8 | `depth` | 0 = top level; n = nested under the nearest preceding record of depth n−1 |
| +0x0D | 1 | - | reserved | Zero |
| +0x0E | 2 | u16 | `title_len` | |
| +0x10 | var | tstr | `title` | UTF-8, `title_len` bytes |

Records are ordered by `start_ms`, strictly increasing at equal depth. Record 0 must have `start_ms` = 0. Every record's `start_ms` must be below `duration_ms`: a chapter cannot start at or after the end of the program. It follows that every `seek_entry` is below `entry_count` (A.11).

A chapter jump is therefore one entry read and one ranged read, followed by a sub-quantum decode-discard to the exact `start_ms`. Chapter boundaries are preserved exactly. They are not moved to a time grid.

Throughout this addendum, "chapter index *k*" means the *k*-th record of this table in file order, regardless of depth. Record *k*'s span is [`start_ms`ₖ, `start_ms`ₖ₊₁), or to end of program for the last record. A parent record that shares its start with its first child has an empty span, which is permitted. Per-chapter structures (`PROT` key IDs, `TRSC`/`SYNC` chunk directories) simply carry empty or all-zero entries at such indices.

## A.8 `TRSC`: transcript index

The body is a chapter-indexed directory only. The compressed chunks it addresses live in the tail-of-file `CDAT` section (A.12). Chunk offsets are **absolute file offsets** and must point inside `CDAT`'s body.

Directory:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 4 | u32 | `chapter_count` | Must equal `CHAP.chapter_count` |
| +0x04 | 1 | u8 | `granularity` | 0x01 = sentence spans only. 0x02 = sentence spans with nested word timing |
| +0x05 | 3 | - | reserved | Zero |
| +0x08 | 16×n | - | `chunk_dir[chapter_count]` | Per-chapter chunk descriptors |

Chunk descriptor (16 bytes): `chunk_off` u64 (absolute), `comp_len` u32, `raw_len` u32. A chapter with no transcript has an all-zero descriptor.

Each chunk is a zstd frame, under the rules below.

**Chunk frames (normative).** These rules apply to every chunk in `CDAT`, whichever section addresses it:

- A chunk is exactly one zstd frame. Skippable frames and concatenated frames are not allowed.
- No dictionary. The frame carries no dictionary ID.
- The frame header carries the content size, and it equals the descriptor's `raw_len`.
- The frame's window is at most 8 MiB (8 388 608 bytes). This is the limit RFC 8878 recommends for interoperability.
- `raw_len` is at most 268 435 456, the same cap as `comp_len`.
- A content checksum is permitted. A reader verifies it when present.

A reader should decompress in a stream and not allocate `raw_len` bytes up front. With the window capped, its working memory is bounded whatever `raw_len` says. A chunk that breaks any of these rules is skipped (A.15).

A transcript chunk's decompressed content is a packed span stream. The span record is all varint-based, to exploit delta locality:

| Field | Type | Notes |
|-------|------|-------|
| `start_delta` | varint | ms since previous span's `start_ms` (first span: since chapter `start_ms`) |
| `dur` | varint | Span duration, ms |
| `text_len` | varint | |
| `text` | bytes | UTF-8, `text_len` bytes |
| `word_count` | varint | Present iff granularity 0x02; 0 permitted |
| words | - | `word_count` × { `w_start_delta` varint (ms since span start), `w_off` varint, `w_len` varint }. Each word is identified by byte range [`w_off`, `w_off`+`w_len`) into `text` |

A reader must check that `text_len` fits within the bytes remaining in the chunk, and that `w_off` + `w_len` ≤ `text_len` for every word (A.1).

Words are addressed by byte range into `text`, not by repeated strings. That keeps word timing compact, at a few varint bytes per word. It is not free, though. The timing stream compresses far worse than the prose it annotates. On typical narration, word-level chunks run roughly twice the size of sentence-level ones. The whole-book consequences appear in §4.2 of the main paper and in the A.14 example.

Chunk encryption is a publisher policy option. `sflags` bit 1 on the `TRSC`/`SYNC` section framing records it, and the packager writes that bit. **Chunk bodies in `CDAT` are ciphertext if and only if `sflags` bit 1 is set on the addressing section *and* header flag bit 0 is set.**

The keys and nonce come from `PROT` and the fixed header. An unprotected file that carries the election therefore holds its chunk bodies in cleartext. The election takes effect when the file is protected (A.6). Readers must test both conditions. Testing `sflags` bit 1 alone is a defect that will attempt to decrypt cleartext.

**Ciphertext must not look like cleartext (normative for a writer).** `CHUNK-ENC-CONJUNCTION` (A.15) tells an encrypted chunk from a cleartext one by the four bytes at `chunk_off`. A packager must not produce an encrypted chunk whose first four bytes are `28 B5 2F FD`, the zstd frame magic. The chance is 2⁻³² per chunk. A packager that meets it protects again with a different `enc_nonce`. It must not write the file.

When encryption is in effect, chapter *k*'s chunk in `CDAT` is independently encrypted under the A.6 counter construction, using the key that protects chapter *k*'s audio. That key is `key_ids[k]` under per-chapter granularity (0x01) and `key_ids[0]` under per-title granularity (0x00).

Text scope therefore coincides exactly with audio scope. A license granting chapter *k*'s key decrypts chapter *k*'s transcript and sync chunks, and decrypts exactly the audio packets `P(k)` through `P(k+1)`−1 (A.6). A chapter-one preview exposes chapter-one text and chapter-one audio and nothing else. A per-chapter rental carries its own read-along text.

**Chunk counter construction (normative).** In place of the packet sequence number, the counter uses the 48-bit value `(1 << 47) | (domain << 40) | (seg << 32) | k`. `domain` is 0x00 for `TRSC` and `0x01 + e` for `SYNC` edition *e* (A.9). `k` is the u32 chapter index. `seg` is the **1 MiB segment index within the chunk**. For a chunk byte at offset *b* from the first byte of the chunk:

```
seg = ⌊b / 1 048 576⌋            (0 ≤ seg ≤ 255)
j   = ⌊(b mod 1 048 576) / 16⌋   (0 ≤ j ≤ 65 535)
```

| Bits | Width | Field |
|------|-------|-------|
| 47 | 1 | Always 1. Separates chunk keystreams from audio-packet keystreams (A.10 forbids audio *s* this high) |
| 40-46 | 7 | `domain` (0x00 = `TRSC`; `0x01 + e` = `SYNC` edition *e*; A.9 caps `edition_count` at 127 so this cannot overflow into bit 47) |
| 32-39 | 8 | `seg`, the 1 MiB segment index within the chunk |
| 0-31 | 32 | `k`, the chapter index, matching the u32 width of `CHAP.chapter_count` |

The segment index exists because one sequence value covers an entire chunk. The u16 block counter `j` alone would address only 65 536 × 16 = 1 048 576 bytes. Without segmentation, a chunk larger than 1 MiB would encrypt its second megabyte with the keystream of its first. Conforming input can reach that size, since A.7 permits a single-chapter file.

A chunk's `comp_len` **must not exceed 268 435 456 bytes (256 MiB)**, the largest chunk `seg` can address. Writers should stay far below this. The working figure is tens of kilobytes per chapter. See A.6 on the prohibition against carrying out of `j`.

**Known-answer vectors, chunks (normative).** Same key and `enc_nonce` as the audio vector in A.6. Each row gives the counter block for one AES block and the 16 keystream bytes it produces. The keystream is the ciphertext of 16 zero bytes at that position.

```
TRSC, k=3, seg=0, j=0        A0 A1 A2 A3 A4 A5 A6 A7  80 00 00 00 00 03  00 00
  chunk offset 0             A7 D5 CD F0 78 D2 49 55 5B CE E6 96 76 80 3F DC

TRSC, k=3, seg=0, j=65535    A0 A1 A2 A3 A4 A5 A6 A7  80 00 00 00 00 03  FF FF
  chunk offset 1 048 560     92 2D 4F 93 26 35 F2 D6 EE 8A 2E 1B D8 DF 9F EA

TRSC, k=3, seg=1, j=0        A0 A1 A2 A3 A4 A5 A6 A7  80 01 00 00 00 03  00 00
  chunk offset 1 048 576     59 35 FC C2 98 7D 2D B0 C0 C6 32 70 5B 4B 1C F8

SYNC edition 1, k=3, j=0     A0 A1 A2 A3 A4 A5 A6 A7  82 00 00 00 00 03  00 00
  chunk offset 0             8A 76 15 30 C9 CD 80 1C CF 17 06 08 59 6E 29 24
```

Two wrong answers at chunk offset 1 048 576 are worth recognizing. An implementation that lets *j* wrap repeats the offset-0 keystream, `A7 D5 CD F0` and so on. An implementation that carries out of *j* uses counter block `... 80 00 00 00 00 04 00 00` and produces `98 65 62 AD 2F 46 30 3D 9D CD 89 71 B2 D6 91 15`, which is chapter 4's keystream.

## A.9 `SYNC`: cross-edition sync map

Body: an edition directory with per-edition chapter-chunk directories. As with `TRSC`, the section is directory-only. Chunk bodies live in `CDAT`, and chunk offsets are **absolute file offsets** pointing inside `CDAT`'s body.

| Offset | Size | Type | Field |
|--------|------|------|-------|
| +0x00 | 2 | u16 | `edition_count` (≤ 127, so the 7-bit keystream domain `0x01 + e` in A.8 cannot overflow) |
| +0x02 | 6 | - | reserved (zero) |
| +0x08 | - | - | `edition_count` edition descriptors, packed |

Edition descriptor:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 1 | u8 | `locator_scheme` | 0x01 = EPUB CFI (tstr locators). 0x02-0x7F reserved for open schemes; 0x80-0xFF private/proprietary |
| +0x01 | 1 | u8 | `anchor_granularity` | 0x01 = sentence, 0x02 = paragraph |
| +0x02 | 2 | u16 | `edition_id_len` | |
| +0x04 | 32 | bytes | `content_hash` | SHA-256 identifying the edition text the map was aligned against. The bytes it is computed over are defined by whoever issues `edition_id`, not by this addendum. A reader compares the value with one it obtains for the edition it holds. It does not compute it |
| +0x24 | var | tstr | `edition_id` | ISBN or platform identifier |
| 0x24 + `edition_id_len` | 4 | u32 | `chapter_count` | Must equal `CHAP.chapter_count` |
| 0x28 + `edition_id_len` | 16×n | - | `chunk_dir[chapter_count]` | Descriptors as in A.8 (absolute offsets into `CDAT`) |

**Descriptor layout and walk (normative).** Fields are packed with **no alignment padding**. A descriptor's total size is `40 + edition_id_len + 16 × chapter_count`. That is 36 bytes fixed through `content_hash`, then `edition_id`, then 4 for `chapter_count`, then the directory. Descriptor *e*+1 begins immediately after descriptor *e*. Nothing is padded, so `chapter_count` and the chunk descriptors are frequently unaligned. Readers must use unaligned-safe loads.

Reaching edition *e* therefore requires a sequential walk, and a reader must bound it. Each computed descriptor size must fit within the remaining `SYNC.body_len`. After `edition_count` descriptors the walk must have consumed the body exactly. A reader should build an in-memory index at open, so that it pays for the walk once.

Chunk encryption follows A.8's construction with domain `0x01 + e` for edition *e*, gated by `sflags` bit 1 on the `SYNC` framing.

Each chunk decompresses to a packed anchor stream, ordered by `audio_ms`:

| Field | Type | Notes |
|-------|------|-------|
| `audio_delta` | varint | ms since previous anchor (first: since chapter `start_ms`) |
| `aflags` | u8 | Bit 0: `AUDIO_ONLY`, this anchor opens a span with no text counterpart. Bit 1: `TEXT_ONLY`, a locator span with no audio counterpart (its `audio_delta` is 0). An anchor with both bits set is invalid. Bits 2-7 reserved |
| `locator_len` | varint | |
| `locator` | bytes | Encoding per `locator_scheme`. An `AUDIO_ONLY` anchor has no text position, so its `locator_len` is 0 |

A reader must check that `locator_len` fits within the bytes remaining in the chunk (A.1).

**Translation rule (normative).**

- *Audio to text.* The governing anchor for time *t* is the last anchor with `audio_ms` ≤ *t*, skipping `TEXT_ONLY` anchors. If that anchor is flagged `AUDIO_ONLY` (*t* falls in a span with no text counterpart), translation clamps to the nearest preceding anchor that carries neither flag.
- *No position.* If no anchor carrying neither flag precedes *t* within the chapter's chunk, translation returns no position. A reader does not search the previous chapter's chunk. The client falls back to the chapter start. A chapter that opens with a narrator introduction is the common case.
- *Text to audio.* The rule is symmetric: skip `AUDIO_ONLY` anchors and clamp across `TEXT_ONLY` spans. But it needs an ordering over locators, and that ordering belongs to the locator scheme. This addendum defines none, for any scheme. The client supplies the comparison. A reader with no comparison can translate a locator only when it matches an anchor's locator byte for byte.

Clients must treat translated positions as sentence-accurate, not sample-accurate.

## A.10 `AUDI`: audio payload

The body is a contiguous run of packet records with no gaps:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 2 | u16 | `plen` | Payload byte length, 1-65 535 |
| +0x02 | var | bytes | `payload` | One Opus packet containing **exactly one 20 ms frame** (cleartext), or its AES-CTR ciphertext of identical length |

Exactly one frame per packet is a profile requirement. It is more than a container convenience: implicit timestamps (below) are well-defined only if every record advances program time by the same fixed step. Multi-frame Opus packets are forbidden in LFAC payloads.

Packet sequence numbers *s* (used in the A.6 counter block) are implicit. The first record in the body is *s* = 0, and *s* increments by one per record. *s* must stay below 2⁴⁷ (bit 47 clear), which reserves the upper half of the sequence space for chunk keystream domains (A.8).

Timestamps are likewise implicit and lie exactly on the 20 ms lattice. Packet *s* occupies media time [*s* × 20, (*s* + 1) × 20) ms, exactly, for every conforming file.

**Priming and media time (normative).** Before encoding, the packager prepends `(960 − (L mod 960)) mod 960` samples of digital silence to the program, where *L* is the encoder's priming length. The packager must query *L* (`opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD, &L)`) and must not assume a value. It is configuration-dependent and not guaranteed stable across libopus versions. The priming region therefore ends exactly on a record boundary, and `pre_skip` is a multiple of 960 (A.3). What the packager feeds the encoder for that region is nothing but silence. What a decoder produces for it is silent up to codec pre-echo: where a program begins abruptly at level, the codec spreads the onset back by a few milliseconds across the record boundary. A packager may fade in the first few milliseconds of such a program. A master that opens in room tone, as narration normally does, needs nothing.

**Media time 0 is the first decoded sample of record *s* = 0.** Decoders must not discard samples on the basis of `pre_skip`. The packager is responsible for the priming region being inaudible. `pre_skip` is carried so a decoder can report how much of the program's head is priming. It is not a value to act on.

**Two time bases, and which one this addendum uses (normative for a writer).** The encoder delays its input by its lookahead *L*. Sample *m* of the padded program the packager feeds to the encoder comes out of the decoder at media sample *m* + *L*. The two lattices are *L* samples apart, 6.5 ms with today's libopus.

Every position this addendum stores or tests is **media time**: chapter starts, seek entries, transcript spans, sync anchors, pause-map entries (A.13), waveform spans (A.13), and the reset span below. A packager that analyzes the encoder's input adds *L* samples to every position it derives. Packet *s* therefore covers padded-input samples *s* × 960 − *L* up to (*s* + 1) × 960 − *L*. Any input position before sample 0 counts as silence.

So *s* = *t* / 20 exactly, and seek discard is exactly (*t* − *t_start*) × 48 samples per channel, where *t_start* is the decode-start timestamp recovered from the seek entry (A.11). It is not A.11's *T*(*i*), which is a packet index. There is no `pre_skip` term in that computation, at any entry, including entry 0. Every timestamp in the file (chapter starts, seek entries, transcript spans, sync anchors) is media time in this sense.

**Program length.** `duration_ms` governs output length unless `FOOT` record 0x05 is present. If it is, that record is authoritative (A.13). For a payload of *N* records, `duration_ms` must satisfy (*N* − 1) × 20 < `duration_ms` ≤ *N* × 20.

**Chapter-start independence (optional).** Where a chapter boundary falls inside a detected pause of at least 200 ms, the encoder **may** reset codec state before encoding packet `P(k) = ⌊start_ms`ₖ` / 20⌋`. The reset is `OPUS_RESET_STATE`, followed by re-applying the configured bitrate, VBR mode, DTX and application settings. A decoder entering the payload at `P(k)` then converges within one packet instead of four. That figure was measured with DTX on, where a reset also brings the encoder out of a DTX run and gives the decoder real packets. With DTX off, on the one long recording measured, a reset did not speed convergence, and in a small informal listening test a decode started at `P(k)` was not told from continuous playback with a reset or without (A.17). The reference encoder does not reset by default.

Where the boundary does not fall in such a pause, the encoder **should not** reset. A reset moves an artifact more than it removes one. It trades unconverged output at the start of a chapter-scoped preview for a brief MDCT overlap seam in continuous playback through the boundary. The unconverged output was not heard in a small informal listening test (A.17), which makes the trade a poor one outside a pause. The seam is on the order of the 2.5 ms CELT overlap. The pause condition keeps that seam inside room tone, where it is inaudible.

A reset does not make `P(k)` independently decodable, and no encoder setting can. Even after a reset, the first packet of a fresh-decoded run stays roughly 13 dB below the signal in error terms, because the MDCT overlap-add tail of the preceding frame is absent. What the pause condition buys is that this residual sits inside room tone, where its *absolute* level is inaudible. The 200 ms floor is set so that the boundary is quiet across a nominal convergence window of 80 ms, the four packets of A.11's pre-roll, with roughly 60 ms of margin either side.

**What "inside a pause" means (normative for a writer that resets).** The pause must cover the whole span from 60 ms before the first sample of packet `P(k)`, in media time, to 60 ms after the end of the convergence window that follows it. With the 80 ms window that span is 200 ms, which is where the floor comes from. A boundary that merely touches a pause does not qualify. The 80 ms window is a nominal value, fixed here so that the span is the same for every writer. It is not a measured convergence time: on real narration, reaching -40 dB took anywhere from one packet to about fifty, and none of it was heard (A.17).

`OPUS_RESET_STATE` also clears the encoder's lookahead buffer in libopus 1.6.1. About 6.5 ms of input at the boundary is replaced by zeros. In media time the gap falls at the start of packet `P(k)`, after the boundary. One measurement on a tone found the first 6.5 ms of that packet fading toward zero, with the level taking the rest of the packet to recover at 16 kbps and recovering at once at 56 kbps. Under the condition above the affected input is room tone. Whether the dip is audible there is a listening question and is open (A.17).

A file in which no boundary is reset is conforming. The only consequence is that a chapter-scoped preview opens on a decoder that has not converged. In a small informal listening test that was not heard (A.17). `P(0) = 0` by A.7 and is independent by construction.

**Record tiling (normative).** The records tile `AUDI.body_len` exactly. A reader walks from offset 0 of the body. At offset *o* it requires *o* + 2 ≤ `body_len`, reads `plen`, requires `plen` ≥ 1 and *o* + 2 + `plen` ≤ `body_len`, then advances to *o* + 2 + `plen`. The walk must terminate with *o* exactly equal to `body_len`. A one-byte residue, or a final record whose `plen` overruns the body, makes the file non-conforming, and the failure is hard (A.15).

This matters beyond framing. The walk yields the record count *N*. `duration_ms` (A.10), `P(chapter_count)` (A.6), `total_samples` (A.13) and `entry_count` (A.11) are all defined against *N*. A payload that does not tile leaves those four constraints undecidable. The 8-byte alignment padding that follows the body (A.1) lies outside `body_len` and is part of no record.

**DTX packets (normative).** A record is a DTX packet iff `plen` ≤ 2. This is libopus's own threshold. `plen` is cleartext in protected files (A.6), so any client can run the test without a key.

A DTX packet indicates that the encoder suppressed transmission. It does **not** indicate that the program is paused at that time. libopus enters DTX only after a sustained run of inactive frames, and leaves it on the first active frame. How long that run must be depends on the signal. Two synthetic measurements put it at roughly 200 ms on digital silence and roughly 400 ms over a low noise floor (A.16). Real narration has a noise floor. DTX packets therefore under-report pauses, and a short inter-sentence pause may produce none at all.

The predicate also fragments the pauses it does mark. Inside a sustained DTX region, libopus emits periodic SILK parameter-refresh packets above 2 bytes. Those read as speech islands in the middle of a marked pause. A client wanting pause positions must read `FOOT` record 0x06 (A.13) and must not derive them from `plen`.

**Random access and record framing (normative).** The exact lattice is also what makes decryption after random access well-defined. A client entering the payload at a seek entry recovers the decode-start packet's sequence number as *s* = timestamp / 20. The entry itself supplies the timestamp (A.11). The client increments *s* per record from there.

A `plen` of 0 is invalid. DTX silence intervals are represented by Opus's own minimal update packets. The packager must store those and not drop them, whatever the encoder advises about transmission. The record stream is therefore never empty over any time range. Framing overhead is exactly 2 bytes per 20 ms = 0.8 kbps.

## A.11 `SEEK`: seek index

Body:

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 4 | u32 | `quantum_ms` | Default 2000. **Must be ≥ 20 and a multiple of 20.** Larger quanta shrink the index for very long programs at the cost of more discarded decode per seek |
| +0x04 | 4 | u32 | `entry_count` | ⌊`duration_ms` / `quantum_ms`⌋ + 1. `SEEK.body_len` must equal 8 + 12 × `entry_count` |
| +0x08 | 12×n | - | `entries[entry_count]` | Fixed 12-byte entries, one per nominal time *i* × `quantum_ms`, *i* = 0 to `entry_count`−1 |

Entry *i* (12 bytes):

| Offset | Size | Type | Field | Notes |
|--------|------|------|-------|-------|
| +0x00 | 8 | u64 | `pkt_off` | Byte offset, **relative to the first byte of `AUDI`'s body**, of the **decode-start packet** for nominal time *i* × `quantum_ms`: the packet `pre_roll` packets before the last packet whose timestamp is ≤ the nominal time, clamped per the chapter and packet-0 rules below |
| +0x08 | 2 | s16 | `ts_adjust_ms` | Timestamp of the decode-start packet = *i* × `quantum_ms` + `ts_adjust_ms`; by construction −20 × (`pre_roll` + 1) < `ts_adjust_ms` ≤ −20 × `pre_roll`, so \|`ts_adjust_ms`\| ≤ 5 120 always fits an s16 |
| +0x0A | 1 | u8 | `pre_roll` | Convergence packets included before the target packet, **after clamping**; decoded output before the requested time is discarded. The nominal, pre-clamp value is fixed. See *Nominal pre-roll* below |
| +0x0B | 1 | - | reserved | Zero |

Entries point at the decode-*start* position, pre-roll included, on purpose. Payload records are length-prefixed and can only be walked forward. An entry pointing at the target packet itself would leave a client no way to reach the pre-roll packets before it.

With decode-start semantics, a seek to time *t* is: read `entries[⌊t / quantum_ms⌋]`, issue a ranged read from `pkt_off`, decode forward, and discard PCM until *t*. The throwaway decode is at most one quantum plus the pre-roll, a few tens of milliseconds of CPU on any modern device.

For protected files the same 12 bytes also seed decryption. The decode-start packet's timestamp is *i* × `quantum_ms` + `ts_adjust_ms`, so its A.6 sequence number is that timestamp / 20, exact on the A.10 lattice.

Entry 0 is degenerate: `pkt_off` 0, `ts_adjust_ms` 0, `pre_roll` 0. The nominal pre-roll can reach before packet 0 only for the earliest entries under very small quanta. When it does, the recorded `pre_roll` is the effective post-clamp count. That keeps the `ts_adjust_ms` inequality above holding by construction.

**Nominal pre-roll (normative).** For `codec_id` 0x01 the nominal pre-roll is exactly **4 packets (80 ms)**. It is not a writer parameter. 80 ms is the figure RFC 7845 specifies for pre-roll when seeking in Ogg Opus. A first measurement, on a synthetic signal, agreed with it: a fresh decoder entering mid-speech reached −40 dB relative error at the fourth packet. Real narration did not bear that out as a general figure (A.17), so the pre-roll rests on RFC 7845 alone. A future `codec_id` defines its own nominal pre-roll.

**Pre-roll inside a DTX run (informative).** Pre-roll converges a decoder only when the pre-roll packets carry signal. Where they are DTX packets (A.10), a decoder that starts there receives nothing to converge on. It produces comfort noise from its own state, and that noise differs sample for sample from what a decoder running continuously produces, for as long as the DTX run lasts. The two agree again once real packets arrive. The difference is one realization of room-tone noise against another. Chapter starts and many seek targets fall in pauses, so this is the usual case there and not an exception. It is why A.15 treats a silent packet as converged.

Fixing it makes the whole `SEEK` body a pure function of `duration_ms`, `quantum_ms`, `CHAP` and the payload's record lengths. Entry *i* is fully determined. With *N* the record count from A.10's tiling walk and *k* the chapter containing entry *i*'s nominal time. That chapter is the last one whose `start_ms` is at or before the nominal time, which also covers a nominal time equal to `duration_ms`:

```
L(i)         = i × quantum_ms / 20         nominal packet index (need not exist)
T(i)         = min( L(i), N − 1 )          the packet the entry targets
D(i)         = max( P(k), T(i) − 4 )       decode-start record index
pre_roll(i)  = L(i) − D(i)
ts_adjust(i) = D(i) × 20 − i × quantum_ms
pkt_off(i)   = byte offset of record D(i) from the first byte of AUDI's body
```

**The nominal index and the target are not always the same packet, and the difference has consequences.** When `quantum_ms` divides `duration_ms`, the final entry's nominal time equals `duration_ms` exactly and *L* = *N*. That packet does not exist: the program's last packet starts at (*N* − 1) × 20. *T* clamps to the last real packet. This is what the `pkt_off` row above describes ("the last packet whose timestamp is ≤ the nominal time").

`pre_roll` is nevertheless measured from *L* and not from *T*, because the seek arithmetic in A.6 and A.11 is defined against the nominal time. Measuring from *T* would put `ts_adjust_ms` at −100 with `pre_roll` 4, which breaks the strict inequality in the entry table. Measured from *L*, the final entry carries `pre_roll` 5 and `ts_adjust_ms` −100, and `ts_adjust_ms` = −20 × `pre_roll` continues to hold exactly. Five is also the truthful figure: the decode-start packet really is five packets before that entry's nominal time.

`P(0) = 0` (A.7), so the chapter clamp subsumes the clamp at packet 0. Entry 0 is degenerate as already stated: *L* = *T* = *D* = 0, `pre_roll` 0, `ts_adjust_ms` 0. For every entry other than the last, *T* = *L* and the formulas reduce to the obvious ones.

**Quantum constraints (normative).** `quantum_ms` must be a multiple of 20. That places every nominal time on the packet lattice, so *L* = *i* × `quantum_ms` / 20 is exact with no floor, and `ts_adjust_ms` = −20 × `pre_roll` exactly. The inequality stated above still holds, now tight at its upper bound. The knob's purpose (A.2) is doubling, so the restriction costs nothing. A `quantum_ms` of 0 would make both `entry_count` and A.7's `seek_entry` a division by zero. That is why the lower bound is stated and not assumed.

`entry_count` must not exceed 2³² − 1. At the 20 ms lower bound on `quantum_ms` that caps `duration_ms` at about 2.7 years, and at the 2000 ms default at about 272 years. The binding limit in practice is the 2 MiB navigation-core bound (A.2), not this one.

**Offset base (normative).** `pkt_off` is relative to the first byte of the `AUDI` section body. The absolute file offset of the decode-start packet is `payload_off + 16 + pkt_off`. The 16 bytes are the A.4 section framing. Recall that A.3's `payload_off` addresses the framing, not the body (A.4).

**Chapter clamping (normative).** An entry's decode-start packet must not precede the first packet of the chapter containing that entry's nominal time. For nominal time *i* × `quantum_ms` falling in chapter *k*, the decode-start packet is at or after `P(k)` (A.6). As with the clamp at packet 0, the recorded `pre_roll` is the effective post-clamp count, and the `ts_adjust_ms` inequality continues to hold by construction.

The effect is that **an entry's decode-start packet and its nominal time always lie in the same chapter**. A seek to an entry's nominal time therefore decodes under one key.

That does not hold for every time the entry serves. Entry *i* serves every *t* from *i* × `quantum_ms` up to the next entry's nominal time, and a chapter may start inside that range. With `quantum_ms` 2000 and chapter *k* starting at 2001 ms, entry 1 has *D* = 96 in chapter *k*−1, yet it serves every seek up to 4000 ms, all of them in chapter *k*.

**Seeks by a chapter-scoped client (normative).** A client that holds the key for the chapter *k* containing *t*, and not the key for the chapter containing the entry's decode-start packet, walks records forward from `pkt_off` to `P(k)` and begins decrypting and decoding there. The walk needs no key, exactly as for a chapter jump (below). Its pre-roll is whatever lies between `P(k)` and the target packet, which may be nothing. A client that holds both keys decodes from the decode-start packet and re-selects the key at `P(k)` (A.6).

The cost is a truncated pre-roll on the few entries immediately following a boundary. That is where a listener is emerging from a pause in any case. The residual cost is an unconverged decoder for the first packets after the boundary. In a small informal listening test it was not heard, with a reset or without (A.17).

**Chapter jumps.** A jump to chapter *k* reads `CHAP[k].seek_entry`, ranged-reads from that entry's `pkt_off`, and walks records forward to packet `P(k)`, computed from `CHAP[k].start_ms`. The walk needs no key. The protection pass leaves every `plen` length prefix in cleartext (A.6), so record boundaries are traversable without decrypting anything. Decryption begins at `P(k)` under `key_ids[k]`. The walk spans at most one quantum of payload, which is under 4 KB at the profile's typical bitrate, and it falls inside the ranged read the client already issues.

Fixed-width entries make lookup a pure index computation: one 12-byte read, even over the network. A 10-hour book at the default quantum is 18 001 entries = 216 012 bytes. `pkt_off` values are non-decreasing across entries. They are strictly increasing whenever `quantum_ms` exceeds `pre_roll` × 20 + 20 ms, which the default vastly does.

## A.12 `CDAT`: chunk data

Present iff `TRSC` or `SYNC` is present. Placed after `AUDI`. Only sections with unrecognized tags (A.2) may sit between the two.

The body is an opaque concatenation of the zstd chunk frames that the `TRSC` and `SYNC` directories address, encrypted where the A.8/A.9 flags apply. Each chunk is aligned to an 8-byte boundary, and the padding between chunks is zero. **The chunks tile the body.** The first chunk starts at the first byte of the body. Each later chunk starts at the first 8-byte boundary at or after the end of the one before it. The body ends where the last chunk ends. Every byte of the body is therefore in exactly one chunk or in the fewer than 8 bytes of padding that follow one. A `CDAT` whose directories are all zero has an empty body. No two descriptors, in any section or edition, may address overlapping bytes. In-place protection would otherwise encrypt the shared bytes twice under different counters. **Chunk order (normative for a writer).** Chunks appear in ascending chapter index. Within one chapter, the transcript chunk comes first, then the sync chunks in edition order. A chapter or edition with an all-zero descriptor contributes nothing. This fixes every `chunk_off`, so two writers given the same chunks produce the same `CDAT`.

Readers navigate exclusively through directory descriptors and must not assume any ordering or contiguity within the body. A reader accepts chunks in any order.

The order groups a chapter's chunks together: chapter 1's transcript chunk sits next to chapter 1's sync chunks, and so on. A client warming a chapter can then usually cover its needs with a single coalesced range request.

## A.13 `FOOT`: footer

The footer body is a sequence of TLV records (`rtag` u8, reserved u8, `rlen` u32, body), terminated by an end record. This lets recovery tools parse it independently of the head of the file:

| rtag | Record | Body |
|------|--------|------|
| 0x01 | Section table backup | Required. u16 count, then per section: 4-byte tag, u64 absolute offset, u64 framed length (framing, body and padding) |
| 0x02 | Checksums | Required. u64 xxHash64 over bytes 0x00 to `footer_off`−1, then u16 count and per-section { 4-byte tag, u64 xxHash64 over the section's framed extent: framing, body and padding, matching the framed length in record 0x01 } |
| 0x03 | Waveform overview | u16 `interval` (in tenths of a second, default 50 = 5 s), u32 `count`, then `count` × u8 peak amplitude. Optional. See below |
| 0x04 | Full cover art | JPEG bytes, verbatim. Optional. Present iff `META.cover_ref` is present, and `cover_ref.len` and `cover_ref.hash` describe exactly these bytes (A.5) |
| 0x05 | Exact program length | u64 `total_samples`; `rlen` = 8. See below |
| 0x06 | Pause map | u16 `min_pause_ms`, u16 reserved (zero), u32 `count`, then `count` × { u32 `start_ms`, u32 `dur_ms` }. Optional. See below |
| 0x00 | End | `rlen` = 24; body is the ASCII trailer `LFACEND.` (8 bytes), then u64 = absolute offset of the `FOOT` section framing, then u64 = xxHash64 (seed 0, stored little-endian per A.1) over the bytes from `footer_off` up to, but not including, the first byte of this end record. The trailer sits at EOF−24, letting a reader locate and parse the footer by scanning back from EOF |

The end record must be the final bytes of the file.

**Record order (normative for a writer).** Records with `rtag` 0x01 to 0x06 appear in ascending `rtag` order. Any records with other tags follow them, also in ascending order. The end record is last. Together with A.12's chunk order this removes the last layout choices a writer had. Two writers given the same metadata, packets, chunks, footer values and packaging options produce identical bytes. A reader accepts records in any order.

**Scope of records 0x01 and 0x02 (normative).** Both records are required. A footer without either fails `FOOT-TABLE-SCOPE`. The `count` in both records is the number of sections present between the fixed header and `FOOT`, listed in file order. That is A.2 rows 1 through 8, plus any section with an unrecognized tag. A reader checks the two records against its section walk by tag, offset and length, and does not need to recognize a tag to do so. Both exclude the fixed header, which is not a section and carries its own CRC-32 (A.3). Both exclude `FOOT` itself. A checksum record cannot cover the record that contains it, and `FOOT` needs no table entry because the end record 0x00 already carries its absolute offset.

Record 0x01 duplicates the section walk and is self-checking against it. A reader that has walked the sections can verify the backup. A reader whose walk has failed can use the backup to recover, which is the case the record exists for.

**Footer integrity (normative).** The end record's trailing xxHash64 covers `FOOT` from its framing at `footer_off` up to the first byte of the end record. That is every byte of the footer except the 30 bytes of that record itself. Record 0x02's whole-file value runs from 0x00 to `footer_off`−1. Together, one checksum or the other covers every byte of a conforming file **except those 30 bytes**. No checksum can reach them: a hash cannot cover the field that holds it.

The end record is self-validating instead. Its `rlen` must be 24, its first eight body bytes must be the ASCII trailer, and its offset field must equal `footer_off`. A reader that finds all three intact, and a footer hash that verifies underneath them, has checked everything checkable.

The end record is the only record that can carry this hash, because it is the only one required to be last. Any other record would have to cover itself. Two consequences follow. **The hash is computed last**, after every other footer record is final, including record 0x02, which lies inside the covered range. And **the protection pass must recompute it** (A.6 step 7).

`rlen` is 24 and not 16, so the ASCII trailer sits at EOF−24 and the end record begins at EOF−30. A reader locating the footer by scanning back from EOF looks for `LFACEND.` at EOF−24.

Structural validation is retained alongside the hash. The hash does not replace it. A reader must be able to reject a malformed footer before it has read enough to verify a checksum over it, and also when the corruption is what moved the end record in the first place.

The TLV records must tile the footer body exactly. A reader walks from the first byte of the body. At offset *o* it requires *o* + 6 ≤ `body_len`, reads `rtag`, the reserved byte and `rlen`, requires *o* + 6 + `rlen` ≤ `body_len`, and advances. The walk must terminate on the end record 0x00, which must be last, must have `rlen` = 24, and must end exactly at `body_len`.

A footer that does not tile, or whose hash does not verify, is skipped in its entirety. A reader must not act on records parsed before the fault. A footer that fails either check is a footer whose record boundaries cannot be trusted.

**Unrecognized and repeated records (normative).** A reader skips a record whose `rtag` it does not recognize, using `rlen`. The record still takes part in the tiling walk and still lies inside the footer hash. This is what lets a later version add optional records, as 0x05 and 0x06 were added, without breaking older readers. `rtag` values 0x07-0x7F are reserved for future versions of this addendum. Values 0x80-0xFF are for private use. Each of the `rtag` values 0x00-0x06 appears at most once. A footer that repeats one is skipped in its entirety.

**Record 0x02: reader behavior.** A reader is not required to verify either kind of value. A streaming client never holds the whole file. A reader that does verify acts as follows. On a per-section mismatch in an optional section (`TRSC`, `SYNC`, `CDAT`), it skips that section. On a per-section mismatch in any other section, or on a whole-file mismatch, it reports the file as corrupt. A conformance tool always verifies both (A.15).

**Record 0x03: waveform overview.** `count` is ⌈`duration_ms` / (`interval` × 100)⌉, and `interval` is at least 1. Byte *n* covers media time from *n* × `interval` × 100 ms up to the next byte's start, or to the end of the program. Its value is the peak absolute sample in that span, across all channels, mapped linearly: `round(255 × peak)` with full scale as 1.0. The samples measured are the program as fed to the encoder, after any gain the packager applied, placed in media time as A.10 defines. The first *L* samples of media time, which precede any input, count as silence. The mapping is linear because narration peaks sit in the top 10 dB or so, and a linear scale spreads that range over most of the byte.

**Record 0x05: exact program length.** Optional. When present it is authoritative for output length and supersedes the `duration_ms` rule in A.10. A decoder rendering the whole program emits exactly `total_samples` samples per channel and discards the remainder of the final record.

`duration_ms` counts whole milliseconds, and one millisecond is 48 samples at 48 kHz. Without this record a program's end can land only on a 48-sample boundary. Opus decodes in whole 960-sample frames, so the final packet always overshoots the true end, and something must say how much to discard. Ogg Opus says it with a final granule position. This record is LFAC's equivalent.

The record is in the footer and not the fixed header because A.3 is fully allocated. It does not redefine `duration_ms` because that would change `entry_count` in A.11 and every timestamp derivation in the format.

For a payload of *N* records, `total_samples` satisfies (*N* − 1) × 960 < `total_samples` ≤ *N* × 960, and `duration_ms` must equal ⌈`total_samples` / 48⌉. The ceiling is deliberate, in preference to rounding or truncation. A reader that ignores this record emits up to 47 samples too many, never too few. Those samples are the packager's tail padding. They are silence, never content.

The packager pads the tail of the program with digital silence to a whole 960-sample record, exactly as it pads the head for `pre_skip` alignment (A.10). `total_samples` records where the content actually ended, before that padding. It counts samples of the 48 kHz program the packager encoded, starting from media time 0.

`pre_skip`, which is the head padding plus the encoder's lookahead, is a whole number of records and is counted in `total_samples`. The length of the encoded program's content is therefore exactly `total_samples` − `pre_skip` samples at 48 kHz, which makes reconstruction exact in both directions at that rate. This record exists to provide that property.

**Resampled sources.** For a source of *n* samples at a rate *r* other than 48 000, the content length is ⌈*n* × 48 000 / *r*⌉ samples. The writer trims or pads its resampler's output to exactly that count, so that two writers agree on `total_samples` for the same source. The round trip is exact for the 48 kHz program. It is not a round trip to the original sample rate.

Sub-millisecond end-of-program error is otherwise invisible to playback and irrelevant to seeking, which stays sample-exact under A.10. It matters for bit-exact round-trip testing, gapless concatenation, and sample-accurate alignment against external assets.

Writers that know the exact source length must emit this record. A writer re-encoding from a source whose own length is already frame-quantized may omit it, and `duration_ms` then governs as in A.10. Record 0x02's whole-file hash stops at `footer_off`−1 and so does not reach this record. The end record's footer hash does, so the record is covered, as is the full-resolution cover art.

**Record 0x06: pause map.** Optional. Entries are sorted by `start_ms`, do not overlap, and lie within `duration_ms`. `min_pause_ms` declares the shortest pause the map records, so a client can tell "no pause here" from "below this writer's threshold". Writers should use 150 ms. Writers should not exceed 200 ms, so that the map can always answer the 200 ms reset test in A.10.

Entries are 8 bytes and the array is binary-searchable. That suits the smart-speed use case: given a playback position, find the pause containing it in one lookup.

The packager computes nothing new to emit this. §6.2 of the main paper already builds a silence map to drive DTX. This record is that map, serialized. At a 150 ms threshold a 10-hour narration title runs to roughly 10 000 pauses, about 80 KB. The record sits in the footer, outside the navigation core, and only clients that want it fetch it.

The record exists because DTX packets do not identify pauses. libopus enters DTX only after a sustained run of inactive frames, roughly 200 to 400 ms depending on the noise floor (A.10). A short inter-sentence pause may produce no DTX packet at all, and periodic SILK parameter-refresh packets fragment the pauses DTX does mark. A client wanting pause positions reads this record. Where it is absent, a client may fall back to the `plen` ≤ 2 predicate (A.10), understanding that it will miss or under-report short pauses.

## A.14 Worked example

A 10-hour, single-narrator, DRM-protected title with word-level transcript and one EPUB sync map, 24 chapters, encoded at ~16 kbps:

| Region | Offset (approx.) | Size |
|--------|------------------|------|
| Fixed header | 0x00 | 64 B |
| `META` (with 28 KB thumbnail) | 0x40 | ~31 KB |
| `PROT` (per-title key) | ~0x7C58 | 40 B |
| `CHAP` (24 chapters) | ~0x7C80 | ~1.1 KB |
| `TRSC` directory | ~0x8100 | 408 B |
| `SYNC` directory (1 edition) | ~0x82A0 | ~480 B |
| `SEEK` (18 001 entries) | ~0x84A0 | ~216 KB |
| `AUDI` | ~0x3D2A0 | ~72 MB |
| `CDAT` (transcript ~740 KB, sync ~65 KB) | ~0x44E7500 | ~805 KB |
| `FOOT` | ~0x45AC000 | ~95 KB |

The navigation core is everything through `SEEK`. It totals ~250 KB against the 2 MiB bound, dominated by the seek index as intended.

The first-fetch budget: a client requesting bytes 0-65 535 obtains the header, all of `META`, `PROT`, `CHAP`, both directories, and the first ~30 KB of `SEEK`. That is enough to render the full book UI, begin license acquisition, and (for early positions) even compute the resume offset. One further ranged read enables playback anywhere. It can be the rest of `SEEK`, or merely the 12 bytes covering the resume position. Transcript and sync chunks follow lazily per chapter from `CDAT`.

The footer figure assumes a pause map (record 0x06) at a 150 ms threshold. Without one it is ~15 KB.

The unprotected canonical of this title has identical length and identical offsets throughout. It differs only in:

- the payload bytes;
- the header's flag bit 0, `enc_nonce` and `crc32`;
- the `PROT` `scheme`, `subsample_enc_len` and `key_ids` fields;
- the `CDAT` chunk bodies, where chunk encryption is elected;
- `FOOT` record 0x02, together with the footer hash in the end record (A.6).

## A.15 Conformance notes

A minimal conforming *reader* implements: header parse and CRC check, section skip-by-length, `CHAP` and `SEEK` parse, `AUDI` framing, and Opus decode. Transcript, sync, chunk data, protection, and footer records are all skippable.

A minimal conforming *writer* must additionally honor:

- 8-byte section alignment;
- chapter `seek_entry` consistency (A.7);
- non-decreasing seek offsets;
- exactly one 20 ms frame per packet;
- the 2 MiB navigation-core bound (A.2);
- header flag bit 2 clear (A.2);
- the A.6 scheme/flag consistency rules (`PROT` present and zeroed in unprotected files);
- directory chunk offsets resolving inside `CDAT`'s body;
- when writing protection, the A.6/A.8 counter constructions exactly.

**Named rules.** A conformance tool should report these individually. "Hard" means reject the file. "Soft" means skip the offending optional structure and report.

A conformance tool judges a file in one of two roles. As a **writer check**, the default, it asks whether a conforming writer could have produced the file, and applies every rule at its strictest stated severity. As a **reader check**, it reports what a conforming reader does with the file. Rules whose severity differs by role say so in the table.

**Three results.** A rule passes, fails, or is **not evaluated**. "Not evaluated" is never a pass. The table's last column says what each rule needs. A rule is not evaluated when any rule it needs has failed or was itself not evaluated, and the tool names the rule that blocked it. The dependency is transitive, and it is the whole definition: a tool derives the result from the table, not from judgment.

Four conventions keep the column short:

- **Every rule needs `HDR-MAGIC-VERSION`.** A file with the wrong magic or major version is not an LFAC 1.0 file, and nothing else is evaluated. This is not repeated in the table.
- **Every rule that reads past the 64-byte header needs `SECT-FRAMING-BOUNDS`.** That is every rule except `HDR-CRC-VARIANT`, `HDR-CODEC-CHANNELS`, `HDR-FLAG-RESERVED`, `HDR-PRESKIP-LATTICE` and `HDR-CORE-BOUND`. This is not repeated either.
- **"Footer"** in the column stands for `FOOT-RECORDS-TILE`, `FOOT-END-RECORD` and `FOOT-HASH` together. A footer that fails any of them is void.
- **"Keys"** means the rule reads bytes that are ciphertext in a protected file. Without the keys it is not evaluated for those bytes.

`HDR-CRC-VARIANT` blocks nothing. A wrong CRC variant is the mistake a new writer is most likely to make, and its author needs the other results. Where the header's offsets disagree with the section walk, the walk wins, as it does for the flags (A.2): `HDR-OFFSETS` fails and evaluation carries on from the walk.

**Nothing to check is a pass.** A rule about an optional structure that the file does not contain passes. That covers an absent `TRSC`, `SYNC` or `CDAT`, an absent optional footer record, and an edition or chapter with an all-zero descriptor. A file with a transcript and no sync map therefore passes `SYNC-DESCRIPTOR-WALK`, and its chunk rules run on the transcript's chunks. A missing *required* section is different. It fails `SECT-ORDER`, and the rules that read that section directly are not evaluated: `META-WELLFORMED` and the body-length part of `META-BODY-CAP` for `META`; `PROT-FIELDS-VALID` for `PROT`; `CHAP-RECORDS-VALID` for `CHAP`; `SEEK-QUANTUM-VALID` for `SEEK`; `AUDI-RECORDS-TILE` and `AUDI-PLEN-NONZERO` for `AUDI`; `FOOT-RECORDS-TILE` and `FOOT-END-RECORD` for `FOOT`. Every other rule about that section depends on one of these through the Needs column, so the rest follows. `SECT-ORDER` failing for any other reason, such as two sections in the wrong order, blocks nothing: the walk still reaches every section.

It follows that a rule goes unevaluated for one of three reasons only: a rule it needs failed, a required section it reads is missing, or keys were not supplied. The first two always come with a failure.

**Instances and parts.** A rule that applies per section, per chunk or per record is reported once. So is a rule whose Needs cell is written "by part". It fails if any instance or part fails. It is not evaluated if none could be evaluated. Otherwise it passes, and the tool lists the instances or parts it could not evaluate. Which ones those are follows from the Needs column and from which keys were supplied.

**File verdicts.** A conformance tool gives each file one of three verdicts:

- **Conforming:** every rule passed, with no instance or part left unevaluated.
- **Non-conforming:** at least one rule failed.
- **Incomplete:** nothing failed, but something was not evaluated. Since the other two reasons always come with a failure, that can only mean keys were needed and not supplied. The file is conforming as far as it could be checked.

| Rule | Check | Severity | Needs |
|------|-------|----------|-------|
| `HDR-CRC-VARIANT` | Header CRC verifies under CRC-32/ISO-HDLC (A.1). Not separately checkable. A suite must include a golden file whose stored CRC is correct only under that variant, so a wrong-variant reader fails at the first file and not silently at interop | Hard | - |
| `HDR-PRESKIP-LATTICE` | `pre_skip mod 960 == 0` (A.3) | Hard | - |
| `HDR-DURATION-RECORDS` | (*N* − 1) × 20 < `duration_ms` ≤ *N* × 20 (A.10) | Hard | `AUDI-RECORDS-TILE` |
| `HDR-FLAGS-SECTIONS` | Bit 1 iff `TRSC` present; bit 3 iff `SYNC` present; `CDAT` present iff (bit 1 or bit 3) (A.2) | Hard for a writer; a reader fails soft and prefers the section walk | - |
| `AUDI-FRAME-DURATION` | Every packet carries exactly one 20 ms frame (A.10): `opus_packet_get_nb_frames() == 1` **and** `opus_packet_get_samples_per_frame(pkt, 48000) == 960`. Both conditions are required. A single-frame Opus packet legitimately spans 2.5, 5, 10, 20, 40 or 60 ms, so a frame-count check alone admits a 60 ms packet, which silently desynchronizes every implicit timestamp and AES sequence number downstream of it | Hard | `AUDI-RECORDS-TILE`; keys |
| `AUDI-PLEN-NONZERO` | Every record's `plen` ≥ 1 (A.10) | Hard | - |
| `AUDI-RECORDS-TILE` | Records tile `AUDI.body_len` exactly; the walk ends on the boundary (A.10) | Hard | - |
| `SEEK-ENTRY-EXACT` | Every entry matches the `L`/`T`/`D`/`pre_roll`/`ts_adjust`/`pkt_off` formulas in A.11, including the clamp of *T* to *N* − 1 at the final entry. Subsumes the chapter clamp and the non-decreasing-`pkt_off` requirement, both of which follow from it | Hard | `SEEK-BODY-CONSISTENT`, `AUDI-RECORDS-TILE`, `CHAP-RECORDS-VALID` |
| `SEEK-PKTOFF-BOUNDS` | Every `pkt_off` < `AUDI.body_len`; `entries[0].pkt_off == 0` (A.11). Subsumed by `SEEK-ENTRY-EXACT` but retained: it is checkable from `SEEK` and `AUDI.body_len` alone, whereas `SEEK-ENTRY-EXACT` requires a full payload walk and presupposes `AUDI-RECORDS-TILE` | Hard | `SEEK-BODY-CONSISTENT` |
| `SEEK-QUANTUM-VALID` | `quantum_ms` ≥ 20 and `quantum_ms mod 20 == 0` (A.11) | Hard | - |
| `SEEK-BODY-CONSISTENT` | `SEEK.body_len == 8 + 12 × entry_count`, and `entry_count == ⌊duration_ms / quantum_ms⌋ + 1` (A.11) | Hard | `SEEK-QUANTUM-VALID` |
| `CHUNK-ENC-CONJUNCTION` | Chunk bodies are ciphertext iff `sflags` bit 1 **and** header flag bit 0 are both set (A.8). Structurally testable: a cleartext chunk begins with the four bytes `28 B5 2F FD` (the zstd frame magic number 0xFD2FB528, stored little-endian), so assert the magic is present at every `chunk_off` when the conjunction is false and absent when it is true | Hard | `CDAT-CHUNK-BOUNDS` |
| `CDAT-CHUNK-LEN` | Every descriptor's `comp_len` ≤ 268 435 456 (A.8) | Hard where chunk encryption is in effect, else soft | `TRSC-DIR-VALID`, `SYNC-DESCRIPTOR-WALK` |
| `PROT-SFLAGS-SECTION` | `sflags` bit 1 is set only on `TRSC` or `SYNC` (A.4) | Soft | - |
| `META-CBOR-DETERMINISTIC` | Re-encoding the parsed map reproduces the original bytes (A.5) | Soft, but report. This is the rule that catches a writer whose files will not round-trip | `META-WELLFORMED` |
| `META-BODY-CAP` | Encoded body ≤ 262 144 bytes; `cover_thumb` ≤ 32 768 bytes (A.5) | Soft | By part. Body length: none. `cover_thumb`: `META-WELLFORMED` |
| `SYNC-DESCRIPTOR-WALK` | Descriptor sizes computed per A.9 tile `SYNC.body_len` exactly after `edition_count` descriptors, and every descriptor's `chapter_count` equals `CHAP.chapter_count`. `locator_scheme` is 0x01 or in 0x80-0xFF, and `anchor_granularity` is 0x01 or 0x02 | Soft. A reader skips an edition whose `locator_scheme` it does not know and keeps the others | `CHAP-RECORDS-VALID` |
| `FOOT-RECORDS-TILE` | Footer TLV records tile `FOOT.body_len` exactly and terminate on record 0x00 with `rlen` = 24, and no `rtag` from 0x00 to 0x06 repeats (A.13). On failure the whole footer is skipped, not partially consumed | Soft | - |
| `FOOT-HASH` | The end record's trailing xxHash64 matches the bytes from `footer_off` to the first byte of that record (A.13). On mismatch the whole footer is skipped | Soft | `FOOT-END-RECORD` |
| `FOOT-TABLE-SCOPE` | Records 0x01 and 0x02 are both present and list exactly the sections present before `FOOT`, in file order, including any with unrecognized tags and excluding the fixed header and `FOOT` (A.13) | Soft | Footer, `FOOT-RECORD-LENGTHS` |
| `FOOT-SAMPLES-RANGE` | Where record 0x05 is present: (*N* − 1) × 960 < `total_samples` ≤ *N* × 960, and `total_samples` ≥ `pre_skip` (A.13) | Soft, report | Footer, `FOOT-RECORD-LENGTHS`, `AUDI-RECORDS-TILE` |
| `FOOT-SAMPLES-DURATION` | Where record 0x05 is present: `duration_ms == ⌈total_samples / 48⌉` (A.13) | Soft, report | Footer, `FOOT-RECORD-LENGTHS` |
| `FOOT-PAUSEMAP-ORDER` | Where record 0x06 is present: entries sorted by `start_ms`, non-overlapping, each `start_ms + dur_ms` ≤ `duration_ms`, each `dur_ms` ≥ `min_pause_ms` (A.13) | Soft | Footer, `FOOT-RECORD-LENGTHS` |
| `HDR-FLAG-RESERVED` | Header flag bit 2 is clear (A.2) | Hard | - |
| `HDR-CORE-BOUND` | The header's `payload_off` ≤ 2 097 152, so the navigation core fits in the first 2 MiB (A.2) | Hard for a writer; a reader reports it and continues, since the file is still playable | - |
| `PROT-KEYCOUNT` | `key_count` is 1 under granularity 0x00, and equals `CHAP.chapter_count` under granularity 0x01 (A.6) | Hard | `PROT-FIELDS-VALID`, `CHAP-RECORDS-VALID` |
| `PROT-SCHEME-FLAG` | `scheme` is 0x00 iff header flag bit 0 is clear. When it is 0x00, `enc_nonce`, `subsample_enc_len` and every entry of `key_ids` are zero (A.6) | Hard | `PROT-FIELDS-VALID` |
| `CDAT-CHUNK-BOUNDS` | Every non-zero chunk descriptor has `chunk_off` 8-byte aligned and inside `CDAT`'s body, with `chunk_off + comp_len` not past the end of that body. No two chunks overlap, the padding between chunks is zero, and the chunks with their padding tile the body exactly, leaving no unaddressed bytes (A.8, A.12) | Soft | `TRSC-DIR-VALID`, `SYNC-DESCRIPTOR-WALK` |
| `SYNC-EDITION-COUNT` | `edition_count` ≤ 127 (A.9). On failure `SYNC` is skipped | Soft | - |
| `CHUNK-VARINT-BOUND` | Every varint in a chunk is at most 5 bytes, below 2³² and in shortest form, and every decoded length fits the bytes remaining (A.1, A.8, A.9). On failure the chunk is skipped | Soft | `CHUNK-ZSTD-FRAME` |
| `HDR-MAGIC-VERSION` | `magic` is `LFAC` and `version_major` is 1 (A.3) | Hard | - |
| `HDR-CODEC-CHANNELS` | `codec_id` is 0x01 and `channels` is 1 or 2 (A.3) | Hard | - |
| `HDR-OFFSETS` | `first_section_off` is 0x40. `seek_index_off`, `payload_off` and `footer_off` point at the framing of `SEEK`, `AUDI` and `FOOT` as found by the section walk (A.3) | Hard | - |
| `SECT-ORDER` | Every required section is present exactly once and in A.2's order, with `META` first and `FOOT` last. Optional sections appear at most once, in their A.2 position. A section with an unrecognized tag sits after `META` and before `FOOT` (A.2) | Hard. A file containing an unrecognized section fails for a writer and passes for a reader, which skips it | - |
| `SECT-ALIGN` | Every section framing starts on an 8-byte boundary, and the padding after each body is zero (A.1) | Hard for alignment. Non-zero padding fails a writer; a reader ignores it | - |
| `SECT-SFLAGS-COMPRESS` | `sflags` bit 0 is clear on every section (A.4) | Hard. A reader skips an optional section that has it set | - |
| `RESERVED-ZERO` | Every reserved field and reserved bit is zero (A.1) | Hard for a writer; a reader ignores reserved fields | By part. Header, section framing and `PROT`: none. `CHAP`: `CHAP-RECORDS-VALID`. `TRSC`: `TRSC-DIR-VALID`. `SYNC`: `SYNC-DESCRIPTOR-WALK`. `SEEK` entries: `SEEK-BODY-CONSISTENT`. Footer records: footer, `FOOT-RECORD-LENGTHS`. Anchor flags in chunks: `CHUNK-STREAM-VALID` |
| `PROT-FIELDS-VALID` | `scheme` is 0x00, 0x01 or 0x02. `key_granularity` is 0x00 or 0x01. `subsample_enc_len` is at least 16 under scheme 0x02 and 0 otherwise. `PROT.body_len == 8 + 16 × key_count` (A.6) | Hard | - |
| `CHAP-RECORDS-VALID` | `chapter_count` ≥ 1. The records tile `CHAP.body_len`. Record 0 has `start_ms` 0. Every `start_ms` is below `duration_ms`. `start_ms` is non-decreasing, and strictly increasing between records of equal depth. Every record of depth *n* > 0 has an earlier record of depth *n* − 1 (A.7) | Hard | - |
| `CHAP-SEEK-ENTRY` | Every record's `seek_entry == ⌊start_ms / quantum_ms⌋` (A.7) | Hard | `CHAP-RECORDS-VALID`, `SEEK-QUANTUM-VALID` |
| `TRSC-DIR-VALID` | `TRSC.chapter_count` equals `CHAP.chapter_count`, `granularity` is 0x01 or 0x02, and `TRSC.body_len == 8 + 16 × chapter_count` (A.8) | Soft | `CHAP-RECORDS-VALID` |
| `CHUNK-ZSTD-FRAME` | Every cleartext chunk is exactly one zstd frame with no dictionary ID, a window of at most 8 MiB, and a content size equal to `raw_len` ≤ 268 435 456 (A.8). Checked on ciphertext chunks only when keys are supplied | Soft | `CDAT-CHUNK-BOUNDS`, `CDAT-CHUNK-LEN`; keys |
| `CHUNK-STREAM-VALID` | Every decompressed chunk parses as a span stream (A.8) or an anchor stream (A.9) and consumes exactly `raw_len` bytes. No anchor has both flags set. Every `AUDIO_ONLY` anchor has `locator_len` 0. Every `TEXT_ONLY` anchor has `audio_delta` 0. Checked on ciphertext chunks only when keys are supplied | Soft | `CHUNK-VARINT-BOUND` |
| `META-COVER-REF` | `cover_ref` is present iff `FOOT` record 0x04 is. `cover_ref.len` and `cover_ref.hash` match that record's bytes (A.5, A.13) | Soft | `META-WELLFORMED`, footer |
| `FOOT-END-RECORD` | The end record's body starts with `LFACEND.`, its offset field equals `footer_off`, and the record ends at the last byte of the file (A.13). On failure the whole footer is skipped | Soft | - |
| `FOOT-WAVEFORM-COUNT` | Where record 0x03 is present: `interval` ≥ 1, `count == ⌈duration_ms / (interval × 100)⌉`, and `rlen == 6 + count` (A.13) | Soft | Footer |
| `FOOT-FILE-HASH` | Record 0x02's whole-file xxHash64 matches bytes 0x00 to `footer_off`−1 (A.13) | Hard for a conformance tool; a reader that verifies reports the file as corrupt | Footer, `FOOT-RECORD-LENGTHS`, `FOOT-TABLE-SCOPE` |
| `FOOT-SECTION-HASH` | Every per-section xxHash64 in record 0x02 matches that section's framed extent (A.13) | Hard for a conformance tool; a reader that verifies skips an optional section and reports corruption for any other | Footer, `FOOT-RECORD-LENGTHS`, `FOOT-TABLE-SCOPE` |
| `TEXT-UTF8` | Every string is valid UTF-8 with no leading byte-order mark: chapter titles, `edition_id`, `META` text values, and, in chunks that can be read, span text and the locators of scheme 0x01 (A.1, A.9) | Soft | By part. Chapter titles: `CHAP-RECORDS-VALID`. `META` text: `META-WELLFORMED`. `edition_id`: `SYNC-DESCRIPTOR-WALK`. Span text and locators: `CHUNK-STREAM-VALID` |
| `META-KEYS-VALID` | The `META` map contains no CBOR tags, and every recognized key has the type A.5 states for it | Soft | `META-WELLFORMED` |
| `FOOT-RECORD-LENGTHS` | Each record's `rlen` matches its contents: `2 + 20 × count` for 0x01, `10 + 12 × count` for 0x02, 8 for 0x05, `8 + 8 × count` for 0x06 (A.13). Record 0x03 has its own rule | Soft | Footer |
| `SECT-FRAMING-BOUNDS` | Walking from `first_section_off`, every section's 16-byte framing and its body lie inside the file, and the walk ends exactly at the end of the file (A.4) | Hard | - |
| `META-WELLFORMED` | The `META` body is exactly one well-formed CBOR map whose keys are text strings (A.5) | Soft | - |
| `FOOT-RECORD-ORDER` | Records with `rtag` 0x01-0x06 are in ascending order, then any other records in ascending order, then the end record (A.13) | Hard for a writer; a reader accepts any order | Footer |
| `CDAT-CHUNK-ORDER` | Chunks are in ascending chapter order, and within a chapter the `TRSC` chunk comes first, then `SYNC` chunks in edition order (A.12) | Hard for a writer; a reader accepts any order | `CDAT-CHUNK-BOUNDS` |
| `AUDI-CHAPTER-INDEPENDENT` | For each chapter *k*, decode from `P(k)` with a fresh decoder and compare per packet against the continuous decode trimmed to the same range. A packet is **converged** when the RMS error is below **−40 dB** relative to the continuous decode's RMS over that packet, or when the continuous decode of that packet is itself at or below −50 dBFS RMS, or when the two decodes are identical. Report the first packet index from which every one of the next 50 packets is converged. No index is expected: convergence varies too widely with the material to state one (A.17) | Advisory: report, never fail | `AUDI-FRAME-DURATION`, `CHAP-RECORDS-VALID`; keys |

`AUDI-CHAPTER-INDEPENDENT` is decode-based, not structural, and it can never be an equality assertion. Because of the MDCT overlap, fresh-start and continuous decodes do not agree bit-for-bit at a boundary even when the encoder has reset. An equality check would fail on a correct file.

The reset in A.10 is optional, and conditioned on the boundary falling in a pause. Slow convergence at a boundary is therefore a report and not a defect. It may be a boundary the packager correctly declined to reset.

**Requirements with no rule.** Every file-checkable requirement found so far has a named rule above. Two audits have each missed some, so treat a requirement with no rule as an omission to report, not as permission. The remaining requirements describe behavior, and no file can show whether they were met. They are tested in the implementation, not by a conformance tool. They are:

- reader behavior: skipping unrecognized sections, footer records and `META` keys; rejecting bad varints; bounding the `SYNC` walk; unaligned-safe loads; never acting on a footer that failed; never discarding on `pre_skip`; never deriving pauses from `plen`;
- decryptor behavior: re-selecting the key at each `P(k)`; never carrying out of `j`; reloading the counter block at each 1 MiB segment;
- writer behavior: querying the encoder lookahead; storing DTX packets; emitting record 0x05 when the source length is known; computing the footer hash last; preserving unknown `META` keys on rewrite;
- client behavior: respecting the true-peak ceiling; treating translated positions as sentence-accurate.

One requirement is checkable only in principle. Sequence numbers must stay below 2⁴⁷ (A.10), and no file of plausible size approaches that.

Files violating any "must" in this addendum are non-conforming. Readers should fail soft (skip the offending optional structure) where the violation is confined to an optional section, and fail hard where it affects `AUDI` or `SEEK`.

---

## A.16 Design rationale (non-normative)

This section records why four decisions went the way they did. Each one has an obvious alternative that a reader is likely to reach for. Nothing here adds a requirement.

### Key spans follow the packet lattice, not the seek entry (A.6)

*The alternative.* Start chapter *k*'s key span at the decode-start packet of the chapter's seek entry. That gives chapter *k* its own pre-roll under its own key.

*Why not.* It pulls the key boundary backwards, past audio that belongs to chapter *k*−1. The licensee of chapter *k*−1 then loses the end of their own chapter. At the default quantum and pre-roll:

| `start_ms`ₖ | Span would start at | Chapter *k*−1 audio lost |
|---|---|---|
| 4000 (quantum-aligned) | packet 196 | 80 ms |
| 2001 | packet 96 | 81 ms |
| 6500 | packet 296 | 580 ms |
| 3999 (worst case) | packet 96 | 2 079 ms |

A per-chapter rental would cut off up to two seconds early. A sequential player holding only chapter *k*−1's key would stall before the boundary.

Two other alternatives fail for simpler reasons. Requiring `start_ms` to be 20 ms-aligned contradicts A.7's intent and still supplies no pre-roll. Granting a chapter-*k* licensee `key_ids[k−1]` as well hands over a whole extra chapter, which destroys the isolation that per-chapter keys exist for.

The adopted rule costs chapter *k*−1 under 20 ms. It needs no encoder cooperation. It keeps text scope and audio scope exactly equal (A.8).

### The encoder reset is conditional (A.10)

*The alternative.* Reset codec state at every chapter boundary, so that every chapter start is a clean entry point.

*Why not.* A reset moves an artifact. It does not remove one. Opus carries state between packets: SILK's prediction history and delta-coded gains, CELT's band energies predicted from the previous frame, and the MDCT overlap buffer.

- Without a reset, a client entering at `P(k)` with only chapter *k*'s key gets unconverged output for the first packets, nominally 80 ms. Only chapter-scoped previews and rentals are affected, and in a small informal listening test it was not heard (A.17).
- With a reset, the encoder codes chapter *k*'s opening as though silence preceded it. A client playing continuously through the boundary then hears a brief seam, on the order of the 2.5 ms CELT overlap. That is ordinary sequential playback, the common case.

An unconditional reset would put that seam at every boundary, including boundaries at hard content cuts. The pause condition confines resets to room tone, where the seam is inaudible. Audiobook chapter boundaries almost always sit in room tone, and the analysis pass already knows where the pauses are.

Bitrate was never the issue. An independently coded frame runs perhaps 1.5-3× a normal one. That is roughly 50 extra bytes at each of ~23 boundaries, about 1 KB against a 72 MB file.

### `cover_ref` carries no offset (A.5)

*The alternative.* Keep an absolute offset to the full-resolution art in `META.cover_ref`.

*Why not.* The offset points into `FOOT`, which does not exist yet when `META` is serialized. The packager would have to backpatch it. Under shortest-form integer encoding, replacing a placeholder with a real offset changes the length of `META` and moves every later section. The only fix is to reserve the field at a fixed 8-byte width, which is a second deviation from RFC 8949 §4.2.1.

The field is not needed. The art sits in `FOOT` record 0x04, and `footer_off` in the fixed header already locates `FOOT`. A client that wants the art is reading the tail of the file anyway. Dropping the offset leaves `META` with one deviation (D1) and nothing to backpatch.

If a later version wants art to be fetchable without parsing `FOOT`, the width-reserved offset is the right way to add it.

### Exact program length lives in a footer record (A.13)

| Alternative | Why not |
|--------|---------|
| Redefine `duration_ms` as a sample count | Changes `entry_count` in A.11 and every timestamp derivation in the format, for a sub-millisecond gain |
| Add a field to the fixed header | The 64-byte header (A.3) is fully allocated, so this forces a header revision and breaks 1.0 readers |

The footer is required, is already TLV-extensible, and already carries optional payloads. Record 0x05 costs 14 bytes. The footer is also the right place on the merits. The readers that need sample resolution are doing archival, concatenation or bit-exact testing, and all of those read the whole file. A streaming client never needs it.

### Measurement basis

Several figures in A.10, A.11 and A.15 come from measurement against libopus 1.6.1 at 16 kbps VBR, VOIP, DTX on, 20 ms mono at 48 kHz:

- A fresh decoder entering mid-speech converges at the fourth packet unassisted, and at the second after `OPUS_RESET_STATE`. This sets the 80 ms nominal pre-roll (which also matches RFC 7845's figure for Ogg Opus) and the 200 ms pause floor.
- A reset does not make a packet independently decodable.
- Over a low noise floor, libopus enters DTX only after roughly 400 ms of continuous silence. It marks 0 % of a 300 ms pause and 12 % of a 500 ms one. That is why record 0x06 exists.

A second, independent probe on the same libopus version and settings disagrees with two of these figures:

- On digital silence, DTX began after 200 ms, and a 300 ms pause was 33 % marked. Over a low noise floor it began after about 370 ms, in line with the first measurement. The onset is signal-dependent.
- A fresh decoder reached −40 dB relative error at the sixth or seventh packet, not the fourth. Output became bit-identical to the continuous decode only at about the nineteenth packet.

These figures come from a synthetic signal, on one encoder version, at one bitrate. See A.17.

## A.17 Open questions (non-normative)

None of these blocks an implementation. The measurements quoted here come from one long single-narrator recording with 19 chapter boundaries, coded with libopus 1.6.1, and from a small informal listening test on the same recording. They are enough to correct a claim. They are not enough to set a number.

1. **Convergence is counted two ways.** A.16 reports convergence "at the fourth packet" and "at the second", which may mean three unconverged packets or four. The recommended convention is the count of unconverged packets, because it maps directly onto `pre_roll` and onto milliseconds. The question matters less than it did: the claims that depended on it were removed (item 2), and it remains only for A.16's record of the first measurements.
2. **Convergence at a chapter start.** It is tempting to assume a fresh decoder converges in four packets without a reset and in one with it. By `AUDI-CHAPTER-INDEPENDENT` (A.15), on real narration, that held only in part. With DTX on, 4 of 19 boundaries converged by index 1 without a reset and 15 with one, and an unassisted start took up to a second to come within -40 dB of the continuous decode. With DTX off, 16 converged by index 1 without a reset and 15 with one, so the reset's benefit was mostly the encoder leaving a DTX run. In listening, chapters decoded cold at `P(k)` with DTX off were not told from continuous playback, with a reset or without. So -40 dB is stricter than hearing, at least on that material, and A.15 states no expected index. A.10, A.11 and A.16 keep 80 ms as a nominal window and as RFC 7845's pre-roll. They do not state it as a measured convergence time or as a cost a listener bears. Two things still want more material: the 150 ms `min_pause_ms` recommendation (A.13), and A.10's pause condition, which 7 of the 19 ordinary chapter breaks failed because the narrator starts within 140 ms of the mark.
3. **The lookahead cleared by a reset.** A.10 describes the dip at the start of packet `P(k)`. It was measured on a tone. In the listening test, continuous playback through the 19 boundaries was compared with and without a reset. At the 12 boundaries inside a pause by A.10's condition the two were not told apart. The reset alone was heard at one boundary, which is not inside a pause. That agrees with the condition.
4. **Text-to-audio.** A.9 leaves locator ordering to the client. It also does not say which chapter's chunk holds a given locator, whether anchors run in locator order along the stream, or what the reverse of "no position" is. A later version should define all four for scheme 0x01 (EPUB CFI). Until then text-to-audio is a client matter, and the reference library does not implement it.
5. **The record length costs more than Ogg's lacing.** A.10's 2-byte length is 0.8 kbps at 20 ms a packet. On the recording measured the whole container costs about 0.88 kbps, and the same packets in Ogg, one page a second, cost about 0.62 kbps. The difference is under 2 % of the file. A varint length, as the chunk streams already use (A.8), would be one byte for a packet under 128 bytes, which at narration rates is nearly all of them, and would halve the framing. It is a format change. Version 1.0 keeps the 2-byte length. A later version should weigh it.
6. **DTX can be heard.** In the listening test, the pauses of a file encoded with DTX were heard to click or cut in and out in most passages, and in none with DTX off. In a DTX run the decoder makes comfort noise in place of the recording's room tone, and over 100 ms windows its level was 3.1 dB from the source's on average, against 0.6 dB without DTX. The reference encoder's profile leaves DTX off, at a cost of about 10 % in size on that recording. Nothing in the format changes: A.10's rules for DTX packets stand for any writer that produces them. The measurements in A.16 were taken with DTX on.
