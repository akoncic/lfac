# The LFAC packaging input

*A tool interface of the reference implementation. It is not part of the LFAC format. Where this
document and `lfac-addendum-a.md` differ, the addendum is right and this document has a bug.*

## What it is

A packaging input is a complete description of one LFAC file, before layout. It is a directory
holding one JSON file, `input.json`, and the byte files that JSON names. Every writer consumes it:
the C writer in `liblfac`, and the Python writer in `tests/gen/`.

**The rule that defines it:** a writer computes layout, offsets, derived fields and checksums.
It computes nothing else. Every byte of the output that is not one of those comes from the
packaging input. Two writers given the same packaging input must produce identical files
(A.12, A.13).

`lfacenc` produces a packaging input from audio and a manifest. The two differ in one way that
matters: **every time in a packaging input is media time** (A.10). The manifest is in source
time. `lfacenc` applies the shift between them, and a writer never does.

## Conventions

- `input.json` is UTF-8, with no byte-order mark.
- Paths are relative to the directory that holds `input.json`.
- An absent key and a `null` value mean the same thing: the field or structure is not present in
  the output. An empty string is a present, empty value.
- Integers are JSON integers. No field is written as a string to hold a number.
- Floats are JSON numbers and are read as IEEE 754 binary64, which is how `META` stores them
  (A.5). Write them with enough digits to round-trip.
- Hex strings are lowercase, with no prefix and no separators.
- Unknown keys in `input.json` are an error. This is a test interface, and a misspelled key
  should fail loudly.

## `input.json`

### Top level

| Key | Type | Required | Meaning |
|---|---|---|---|
| `packaging_input_version` | integer | yes | 1 |
| `header` | object | yes | See below |
| `meta` | object | yes | See below. May be empty |
| `cover` | path | no | Full-resolution JPEG. Becomes `FOOT` record 0x04. The writer derives `META.cover_ref` from it |
| `chapters` | array | yes | At least one. See below |
| `audio` | object | yes | See below |
| `protection` | object | yes | See below |
| `transcript` | object | no | Becomes `TRSC` and its chunks |
| `sync` | array | no | One entry per edition, in edition order. Becomes `SYNC` and its chunks. An empty array means no `SYNC` |
| `footer` | object | yes | See below. May be empty |

### `header`

| Key | Type | Required | Addendum field |
|---|---|---|---|
| `channels` | integer, 1 or 2 | yes | A.3 `channels` |
| `pre_skip` | integer, multiple of 960 | yes | A.3 `pre_skip` |
| `duration_ms` | integer | yes | A.3 `duration_ms` |
| `quantum_ms` | integer, at least 20, multiple of 20 | yes | A.11 `quantum_ms` |

`quantum_ms` is given, not chosen. If the navigation core would exceed 2 MiB at this quantum, the
writer rejects the input. Raising the quantum is `lfacenc`'s job, done before it writes the
packaging input.

### `meta`

Every key is optional. A key that is absent here is absent from the CBOR map.

| Key | Type | Addendum key |
|---|---|---|
| `title`, `subtitle`, `publisher`, `language`, `pubdate`, `description` | string | The same name |
| `authors`, `narrators` | array of string | The same name |
| `ids` | object of string to string | `ids` |
| `series` | object: `name` string, `index` float | `series` |
| `loudness` | object: `i_lufs`, `lra`, `tp_dbfs`, all float | `loudness` |
| `speed_hint` | object: `min`, `max`, both float | `speed_hint` |
| `cover_thumb` | path to a JPEG of at most 32 768 bytes | `cover_thumb` |
| `extra` | array of { `key` string, `value_cbor` hex } | Keys this addendum does not define |

`extra` exists so that a file with an unknown `META` key can be built by both writers.
`value_cbor` is the already-encoded CBOR value, copied verbatim. The writer sorts each extra key
into the position A.5's ordering demands. A key in `extra` that A.5 does define is an error.

`cover_ref` is never given. It is derived from `cover`: `len` is the file's size and `hash` its
xxHash64 in canonical form.

### `chapters`

An array of objects, in file order.

| Key | Type | Required | Addendum field |
|---|---|---|---|
| `start_ms` | integer, media time | yes | A.7 `start_ms` |
| `depth` | integer, 0 to 255 | yes | A.7 `depth` |
| `title` | string | yes | A.7 `title` |

`seek_entry` is derived.

### `audio`

| Key | Type | Required | Meaning |
|---|---|---|---|
| `packets` | path | yes | The cleartext `AUDI` body, byte for byte: a run of records, each a u16 little-endian `plen` followed by `plen` payload bytes (A.10) |

The packets file is the section body itself, so it needs no format of its own. The writer walks it
to count records and to find record boundaries for `SEEK`. It reads each `plen` and nothing inside
a payload.

### `protection`

| Key | Type | Required | Meaning |
|---|---|---|---|
| `key_granularity` | `"title"` or `"chapter"` | yes | A.6 `key_granularity`. Sizes `PROT` whether or not the file is protected |
| `elect_chunk_encryption` | object: `trsc` boolean, `sync` boolean | yes | Sets `sflags` bit 1 on each section (A.8). Must be `false` for a section the file does not have |
| `protect` | object or `null` | yes | `null` writes the unprotected canonical. Otherwise see below |

`protect`:

| Key | Type | Meaning |
|---|---|---|
| `scheme` | `"full"` or `"subsample"` | Scheme 0x01 or 0x02 |
| `subsample_enc_len` | integer, at least 16 | Required for `"subsample"`, forbidden for `"full"` |
| `nonce` | hex, 16 digits | A.3 `enc_nonce` |
| `keys` | array of { `key_id` hex, 32 digits; `key` hex, 32 digits } | One entry for `"title"`, one per chapter for `"chapter"`, in `key_ids` order |

A writer given `protect` writes the canonical file and then applies A.6's protection pass. The
result must equal what `lfacprotect` produces from the canonical with the same scheme, nonce and
keys.

### `transcript`

| Key | Type | Required | Meaning |
|---|---|---|---|
| `granularity` | integer, 1 or 2 | yes | A.8 `granularity` |
| `chunks` | array, one entry per chapter | yes | Each entry is `null` (an all-zero descriptor) or a chunk object |

A chunk object:

| Key | Type | Meaning |
|---|---|---|
| `path` | path | The compressed chunk: one cleartext zstd frame, exactly as it will sit in `CDAT` before any encryption |
| `raw_len` | integer | The decompressed length. Must equal the content size in the frame header |

`comp_len` is the file's size. `chunk_off` is derived from A.12's chunk order.

### `sync`

An array of edition objects.

| Key | Type | Required | Addendum field |
|---|---|---|---|
| `edition_id` | string | yes | A.9 `edition_id` |
| `locator_scheme` | integer | yes | A.9 `locator_scheme` |
| `anchor_granularity` | integer, 1 or 2 | yes | A.9 `anchor_granularity` |
| `content_hash` | hex, 64 digits | yes | A.9 `content_hash` |
| `chunks` | array, one entry per chapter | yes | As for `transcript.chunks` |

### `footer`

| Key | Type | Meaning |
|---|---|---|
| `total_samples` | integer | `FOOT` record 0x05. Omit to omit the record |
| `waveform` | object: `interval` integer, `peaks` path | Record 0x03. `peaks` is a file of one byte per interval. Its length must equal the count A.13 requires |
| `pause_map` | object: `min_pause_ms` integer, `entries` array of [`start_ms`, `dur_ms`] | Record 0x06. Entries in media time, sorted, not overlapping |

Records 0x01 and 0x02 and the end record are derived. Record 0x04 comes from the top-level
`cover`.

## What a writer derives

Nothing in this list appears in a packaging input. If a writer needs something that is neither
here nor in `input.json`, that is a gap in this document, and it should be reported.

- Magic, version 1.0, `codec_id` 0x01.
- Header `flags`: bit 0 from `protect`, bit 1 from `transcript`, bit 3 from a non-empty `sync`.
- Every offset, every `body_len`, all alignment padding. `first_section_off` is 0x40.
- Header `crc32`.
- `META`'s CBOR encoding and key order, and `cover_ref`.
- `PROT.key_count`, and zeroed key fields when `protect` is `null`.
- `CHAP.chapter_count` and every `seek_entry`.
- `TRSC.chapter_count`, every `edition_count`, `edition_id_len` and per-edition `chapter_count`,
  and every chunk descriptor's `chunk_off` and `comp_len`.
- The whole `SEEK` body apart from `quantum_ms`.
- The order of chunks in `CDAT` and of records in `FOOT`.
- `FOOT` records 0x01 and 0x02, the end record, and its footer hash.
- All ciphertext, when `protect` is given.

## What a writer must reject

A writer refuses a bad packaging input. It does not repair one. Both writers must reject exactly
the same inputs, so the boundary is a rule and not a list of examples. A writer rejects an input
when any of these three things is true, and accepts it otherwise.

**1. The input breaks this document.** A missing required key, an unknown key, a value of the
wrong type or outside the range a table gives, a path that does not resolve, or a constraint
stated in a table. Examples: `elect_chunk_encryption.trsc` true with no `transcript`; a `chunks`
array whose length differs from the number of chapters; `protect.keys` with the wrong number of
entries; `subsample_enc_len` given for `"full"`; an `extra` key that A.5 defines, or one given
twice.

**2. The input cannot be represented.** A value that does not fit the field the addendum gives
it. Examples: a chapter title or `edition_id` longer than 65 535 bytes; more than 65 535 chapters
under per-chapter keys; a `depth` above 255.

**3. The file would fail an A.15 rule that the writer evaluates.** The writer evaluates every
rule in A.15 **except** the ones that read inside an Opus packet's payload or inside a
decompressed chunk. Those are:

- `AUDI-FRAME-DURATION` and `AUDI-CHAPTER-INDEPENDENT`;
- `CHUNK-VARINT-BOUND` and `CHUNK-STREAM-VALID`;
- the span-text and locator part of `TEXT-UTF8`, and the anchor-flag part of `RESERVED-ZERO`.

Everything else is checked. That includes the rules a writer can only break through its input:
tiling and `plen` in `audio.packets`, the duration range, `pre_skip` and `quantum_ms`, the 2 MiB
core, every `CHAP` constraint, the `META` caps and well-formed, untagged `extra` values, at most
127 editions, a valid `locator_scheme` and `anchor_granularity`, `comp_len` at most 256 MiB,
every `CHUNK-ZSTD-FRAME` condition (read from the frame header, without decompressing),
`total_samples` in range and at least `pre_skip`, the waveform length, and the pause map's
order and bounds.

**Packets and chunk contents are trusted.** A writer lays bytes out. It does not interpret codec
data or text. It never reads an Opus TOC byte and never decompresses a chunk. Whoever produced
the packets and chunks is responsible for what is inside them: `lfacenc` asserts one 20 ms frame
per packet when it encodes, and `lfacconform` checks every file afterward, including every golden
before the freeze. This keeps libopus out of the write path and out of the Python writer.

A disagreement between the two writers about whether to reject an input is a finding, the same as
a byte mismatch.

**Invalid test files are not built from packaging inputs.** A file that must fail a rule the
writer evaluates cannot come out of a writer. `tests/gen/` builds those from its own lower-level
layout code.

## A small example

```json
{
  "packaging_input_version": 1,
  "header": { "channels": 1, "pre_skip": 960, "duration_ms": 5995, "quantum_ms": 2000 },
  "meta": {
    "title": "Example",
    "authors": ["A. Writer"],
    "language": "en",
    "loudness": { "i_lufs": -18.0, "lra": 6.5, "tp_dbfs": -1.2 },
    "cover_thumb": "thumb.jpg"
  },
  "chapters": [
    { "start_ms": 0, "depth": 0, "title": "One" },
    { "start_ms": 3020, "depth": 0, "title": "Two" }
  ],
  "audio": { "packets": "audio.pkts" },
  "protection": {
    "key_granularity": "title",
    "elect_chunk_encryption": { "trsc": false, "sync": false },
    "protect": null
  },
  "transcript": {
    "granularity": 1,
    "chunks": [
      { "path": "trsc-0.zst", "raw_len": 412 },
      null
    ]
  },
  "footer": {
    "total_samples": 287731,
    "pause_map": { "min_pause_ms": 150, "entries": [[2800, 400]] }
  }
}
```

Here `audio.pkts` holds 300 records. `duration_ms` 5995 satisfies 299 × 20 < 5995 ≤ 300 × 20.
`total_samples` 287 731 satisfies 299 × 960 < 287 731 ≤ 300 × 960, and ⌈287 731 / 48⌉ is 5995, as
A.13 requires. `SEEK` gets ⌊5995 / 2000⌋ + 1 = 3 entries. Chapter two starts at 3020 ms, which is
packet 151.

Change `duration_ms` to 6000 and the input is invalid. It still fits the record count, but it no
longer equals the ceiling of `total_samples` / 48, and a writer must reject it.
