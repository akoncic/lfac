# Conformance

The specification states what a conforming file is as 56 named rules, in section A.15 of
[lfac-addendum-a.md](lfac-addendum-a.md). `lfacconform` evaluates every one of them. This page
explains how to use the tool and gives a one-line index of the rules. The rule table in A.15
is the authority: each rule's exact wording, its severity and what it depends on are there.

## Running the checker

```bash
lfacconform book.lfac
```

The tool prints one line per rule and a verdict:

```
HDR-MAGIC-VERSION          pass
HDR-CRC-VARIANT            pass
...
verdict: conforming (56 of 56 rules implemented, role: writer)
```

| Option | Effect |
|---|---|
| `--json` | Machine-readable output |
| `--keys <file>` | Keys for a protected file, one per line: key ID in hex, then the key in hex. Without them, rules that read ciphertext are not evaluated |
| `--as-reader` | Report what a conforming reader does with the file, instead of judging it as a writer's output |

### Results

A rule **passes**, **fails**, or is **not evaluated**. Not evaluated is never a pass. A rule
is not evaluated when a rule it depends on failed, when a required section it reads is
missing, or when it needs keys that were not given. The tool names what blocked it.

A rule about an optional structure that the file does not contain passes.

### Verdicts and exit status

| Verdict | Meaning | Exit status |
|---|---|---|
| Conforming | Every rule passed, and nothing was left unevaluated | 0 |
| Non-conforming | At least one rule failed | 1 |
| Incomplete | Nothing failed, but keys were needed and not supplied | 4 |
| (none) | Usage or I/O error | 3 |

### Two roles

By default the tool judges a file as a **writer's output**: could a conforming writer have
produced it? Every rule applies at its strictest severity. With `--as-reader` it reports what
a conforming **reader** does. Some rules are hard for a writer and tolerated by a reader. A
file with non-zero padding, for example, fails `SECT-ALIGN` as writer output, and a reader
plays it anyway.

"Hard" means the file is rejected. "Soft" means the offending optional structure is skipped
and reported, and the rest of the file is used.

## The rules

### Header

| Rule | Checks |
|---|---|
| `HDR-MAGIC-VERSION` | The magic is `LFAC` and the major version is 1. Every other rule depends on this one |
| `HDR-CRC-VARIANT` | The header CRC verifies under CRC-32/ISO-HDLC |
| `HDR-CODEC-CHANNELS` | The codec is Opus and there are 1 or 2 channels |
| `HDR-FLAG-RESERVED` | Flag bit 2 is clear |
| `HDR-PRESKIP-LATTICE` | `pre_skip` is a multiple of 960 samples |
| `HDR-CORE-BOUND` | The navigation core fits in the first 2 MiB |
| `HDR-OFFSETS` | The four offsets point at the sections the walk finds |
| `HDR-FLAGS-SECTIONS` | The transcript and sync flags agree with the sections present |
| `HDR-DURATION-RECORDS` | `duration_ms` agrees with the number of audio records |

### Sections

| Rule | Checks |
|---|---|
| `SECT-FRAMING-BOUNDS` | Every section's framing and body lie inside the file, and the walk ends at the end of the file |
| `SECT-ORDER` | Required sections are present once and in order, with `FOOT` last |
| `SECT-ALIGN` | Sections start on 8-byte boundaries and padding is zero |
| `SECT-SFLAGS-COMPRESS` | The reserved compression flag is clear on every section |
| `RESERVED-ZERO` | Every reserved field and bit is zero |
| `TEXT-UTF8` | Every string is UTF-8 with no byte-order mark |

### Metadata

| Rule | Checks |
|---|---|
| `META-WELLFORMED` | The body is one well-formed CBOR map with text keys |
| `META-CBOR-DETERMINISTIC` | Re-encoding the map reproduces the original bytes |
| `META-KEYS-VALID` | No CBOR tags, and each recognized key has its stated type |
| `META-BODY-CAP` | The body is at most 256 KiB and the thumbnail at most 32 KiB |
| `META-COVER-REF` | `cover_ref` is present exactly when the footer holds cover art, and describes those bytes |

### Protection

| Rule | Checks |
|---|---|
| `PROT-FIELDS-VALID` | Scheme, key granularity and subsample length are in range, and the body has the right length |
| `PROT-SCHEME-FLAG` | The scheme agrees with the header's protection flag, and key fields are zero in an unprotected file |
| `PROT-KEYCOUNT` | The key count matches the granularity: one, or one per chapter |
| `PROT-SFLAGS-SECTION` | The chunk-encryption flag appears only on `TRSC` or `SYNC` |

### Chapters

| Rule | Checks |
|---|---|
| `CHAP-RECORDS-VALID` | At least one chapter, the first at 0, starts in order and inside the program, depths nest, records tile the body |
| `CHAP-SEEK-ENTRY` | Each chapter's `seek_entry` is its start time divided by the quantum |

### Audio

| Rule | Checks |
|---|---|
| `AUDI-RECORDS-TILE` | The records fill the body exactly |
| `AUDI-PLEN-NONZERO` | No record has length 0 |
| `AUDI-FRAME-DURATION` | Every packet is one 20 ms Opus frame. Needs keys in a protected file |
| `AUDI-CHAPTER-INDEPENDENT` | Advisory. Reports how quickly a decoder started at each chapter converges on the continuous decode. It never fails a file |

### Seek index

| Rule | Checks |
|---|---|
| `SEEK-QUANTUM-VALID` | The quantum is at least 20 ms and a multiple of 20 |
| `SEEK-BODY-CONSISTENT` | The body length and entry count follow from the duration and the quantum |
| `SEEK-PKTOFF-BOUNDS` | Every offset is inside `AUDI`, and entry 0 is at 0 |
| `SEEK-ENTRY-EXACT` | Every entry equals the value the A.11 formulas give, recomputed from the packets and chapters |

### Transcript, sync and chunks

| Rule | Checks |
|---|---|
| `TRSC-DIR-VALID` | The transcript directory matches the chapter count, with a valid granularity and length |
| `SYNC-EDITION-COUNT` | At most 127 editions |
| `SYNC-DESCRIPTOR-WALK` | Edition descriptors fill the body, match the chapter count, and use known enum values |
| `CDAT-CHUNK-BOUNDS` | Chunks are aligned, inside `CDAT`, do not overlap, and fill the body |
| `CDAT-CHUNK-ORDER` | Chunks are in chapter order, transcript before sync |
| `CDAT-CHUNK-LEN` | No chunk is over 256 MiB compressed |
| `CHUNK-ENC-CONJUNCTION` | Chunks are ciphertext exactly when both the section flag and the header flag say so |
| `CHUNK-ZSTD-FRAME` | Each chunk is one zstd frame, with no dictionary and within the window and size caps |
| `CHUNK-VARINT-BOUND` | Varints are at most 5 bytes, below 2^32, in shortest form |
| `CHUNK-STREAM-VALID` | Each decompressed chunk parses as a span or anchor stream and uses exactly its length |

### Footer

| Rule | Checks |
|---|---|
| `FOOT-RECORDS-TILE` | Records fill the body, the end record is last, and no known record repeats |
| `FOOT-END-RECORD` | The trailer, the offset field and the position at the end of the file |
| `FOOT-HASH` | The footer's own hash |
| `FOOT-RECORD-ORDER` | Records are in ascending tag order |
| `FOOT-RECORD-LENGTHS` | Each record's length matches its contents |
| `FOOT-TABLE-SCOPE` | The section table and the checksum record list exactly the sections present |
| `FOOT-FILE-HASH` | The whole-file hash |
| `FOOT-SECTION-HASH` | The per-section hashes |
| `FOOT-SAMPLES-RANGE` | The exact sample count is consistent with the record count and the pre-skip |
| `FOOT-SAMPLES-DURATION` | `duration_ms` is the sample count divided by 48, rounded up |
| `FOOT-WAVEFORM-COUNT` | The waveform has the number of points its interval implies |
| `FOOT-PAUSEMAP-ORDER` | Pauses are sorted, do not overlap, lie inside the program, and are at least the stated minimum |

## Requirements with no rule

Some requirements describe behavior and cannot be shown by a file. A reader must reject a bad
varint, skip sections it does not know, and never act on a footer that failed its checks. A
tool that rewrites a file must preserve metadata keys it does not know. A decryptor must
select the key again at each chapter boundary. A.15 lists these under "Requirements with no
rule". The test suite covers them by driving the library and tools directly.

Two limits are not checked on purpose. Sequence numbers must stay below 2^47, which no file of
plausible size approaches. The seek entry count must fit in 32 bits, which the field's type
already guarantees.

A.15 does not claim its rule list is complete. If you find a requirement in the specification
that no rule checks, please report it as an omission.

## Test files

- `tests/golden/` holds small conforming files that cover each optional feature, with the
  input each was built from.
- `tests/gen/invalid.py` builds one file per way of breaking each rule. The tests check that
  `lfacconform` fails the intended rule and that the reader library rejects or tolerates the
  file as the rule's severity says.
- `tests/fuzz/` holds libFuzzer targets for the reader, the metadata parser and the chunk
  parsers.
