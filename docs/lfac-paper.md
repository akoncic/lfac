# LFAC: A Container Format and Delivery Architecture for Long-Form Spoken Audio

*A design paper for a specialized audiobook and podcast distribution format. It covers the file format, the production pipeline, the delivery infrastructure, and client behavior.*

---

## Abstract

Audiobooks and podcasts ship today in formats built for music (MP3, AAC in MP4) or for real-time communication (Ogg Opus). Neither kind uses what makes long-form spoken audio different. It is encoded once and decoded millions of times. A few voices dominate it. Listeners consume it non-interactively and seek coarsely. It carries rich structural metadata (chapters, transcripts, resume positions) that current containers treat as an afterthought.

This paper specifies LFAC (Long-Form Audio Container): a container format and encoding profile built around the Opus codec, plus the full production and delivery chain. That chain is the server-side packaging pipeline, an optional container-layer DRM scheme with key management, CDN delivery over plain HTTP byte ranges, and the client playback model. Three goals run through the design. Decoding costs as little as possible. One canonical file serves both streaming and offline download. The DRM layer switches on or off in place, never by a change of format.

## 1. Introduction and design goals

Spoken-word audio has a strong asymmetry. A title is encoded once, on server hardware, with no latency constraint. It is then decoded thousands to millions of times on battery-powered phones, watches, e-readers, and cheap Bluetooth audio chips. A defensible design spends effort freely at encode time and saves hard at decode time.

Five goals govern the design.

**G1: Decode efficiency.** The decoder must run comfortably on fixed-point embedded hardware with a small memory footprint. That rules out neural codecs for the baseline path. It argues for a mature classical codec with hardware and OS support.

**G2: Bandwidth and storage efficiency.** Target 12-24 kbps for single-narrator content. Most platforms today ship 64-128 kbps AAC/MP3 files, so a file is 3-6× smaller than what is shipped, and up to an order of magnitude at the extremes of both ranges. It matters for offline libraries and for markets where data is expensive. The low end of the bitrate range is not transparent: at 16 kbps, narration can be told from the source in careful listening.

**G3: Long-form structure as a first-class citizen.** Chapters, synchronized transcripts, loudness data, seek indexes, and playback-speed hints belong in the file. They do not belong in sidecar files or proprietary databases.

**G4: One format, DRM optional.** The encrypted and unencrypted variants of a title must be the same format, come from the same pipeline, and play through the same client code path. Encryption is present or absent per file. DRM lives entirely in the container layer. The codec bitstream is never modified.

**G5: Dumb infrastructure.** One static file on any HTTP server or CDN that supports byte-range requests must be enough for both progressive streaming and offline download. No manifest generation, no segmenting, no origin-side logic.

A sixth, softer goal is to be honest about what DRM achieves. The scheme is business-policy enforcement: it prevents casual sharing and enforces rental expiry and library lending. The threat model says plainly what it does not and cannot prevent.

## 2. Background: codec, container, and profile

Any stored-audio format has three layers. Keeping them separate is what keeps the rest of the design clean.

The **codec** is the compression algorithm: the prediction, quantization, and entropy coding that turn PCM samples into a compact bitstream and back. The **container** is the file structure that wraps codec output: frame layout, timestamps, indexes, metadata, and encryption where it applies. The **encoding profile** is a constrained, documented way of operating the codec for one application, so that quality and file size are predictable across independent encoder implementations.

LFAC does not define a new codec. It adopts Opus (RFC 6716) as its mandatory baseline payload codec and defines everything else: a spoken-word encoding profile (Section 3), a container (Section 4), an encryption layer (Section 5), a production pipeline (Section 6), a delivery model (Section 7), and a client model (Section 8).

The reasons for adopting Opus instead of designing a speech codec are practical.

- Opus is royalty-free. It has battle-tested open-source implementations (libopus) and decoder support in every major operating system and browser.
- Its SILK layer is a linear-predictive speech coder. It is designed for speech at 16-24 kbps, with wideband and super-wideband sampling. Its hybrid mode handles the music beds, intros, and sound design that punctuate podcasts.
- Its packets are cleanly delimited units of configurable duration, and each can be encrypted independently. Its decoder converges from an arbitrary entry point after a short pre-roll. Packet-level encryption and index-based seeking (Section 4.2) are built on those two properties.
- The container treats the payload as opaque packets. A future codec, for example a speaker-adaptive or neural codec once mobile decode cost permits, can arrive under a new codec ID without touching chapters, transcripts, seeking, or DRM.

The container is the durable investment. The codec slot is replaceable.

## 3. The LFAC encoding profile

The profile pins down how encoders must operate Opus, so that files from different pipelines behave the same way.

**Signal classes.** The encoder classifies audio into three segment classes: *narration* (one or a few voices, low background), *mixed* (voice over music beds, crosstalk-heavy multi-speaker), and *music/effects* (no dominant speech). Classification runs offline over the entire program (Section 6). It does not react frame by frame.

**Bitrate and bandwidth.** Narration segments encode in Opus voice mode, mono, wideband (16 kHz) or super-wideband (24 kHz), at a variable bitrate targeting 14-20 kbps. Mixed segments target 24-32 kbps super-wideband, mono or stereo as sourced. Music/effects segments may switch to fullband (48 kHz) at 48-64 kbps for their duration. The profile forbids fullband encoding of narration. Reproducing a single voice at the full 48 kHz wastes bits.

**Frame duration.** 20 ms frames are mandatory. This is the operating point Opus optimizes most, and it gives a convenient packet granularity for encryption and indexing.

**Silence and pauses.** Opus offers DTX (discontinuous transmission) for pauses between sentences and paragraphs. During detected silence the encoder emits minimal comfort-noise update packets that describe room tone, and it skips coding the near-silent waveform. Long-form narration is typically 10-20% pause by duration. DTX engages only after roughly 400 ms of continuous silence. It captures the long pauses between paragraphs and little of the shorter pauses between sentences. The saving is real but smaller than the pause fraction suggests: about 10% on one long single-narrator recording. The reference profile leaves DTX off. In a small informal listening test the comfort noise could be heard cutting in and out in most pauses, and never with DTX off. The format still carries DTX packets, for a writer that wants the saving.

**Loudness.** Every file carries measured integrated loudness (ITU-R BS.1770 LUFS), loudness range, and true-peak values in its metadata block, computed over the final encode. The profile mandates a production target of −18 LUFS integrated for narration content. Clients apply gain from the stored values. They never analyze audio at play time.

**Two-pass encoding.** Encoders under this profile are expected, though not required, to encode in two passes. The first is an analysis pass over the complete program. It builds the segment-class map, the silence map, and the loudness measurements. The second pass encodes with globally optimized bit allocation. The content is not real-time, so lookahead is unlimited and encode latency does not matter. A 10-hour audiobook that encodes in tens of minutes on one server core is acceptable.

**Result.** Under this profile, a clean single-narrator audiobook lands at roughly 12-20 kbps average, which is about 55-90 MB for a 10-hour book. A produced multi-speaker podcast with music beds lands at 24-32 kbps.

## 4. The container format

### 4.1 Layout principles

Two principles determine the physical layout.

The first is **navigation before payload**. A client needs certain structures to render the book's user interface and to start playback at an arbitrary position: identification, metadata, the chapter table, the seek index, and the per-chapter directories for transcript and sync data. All of them sit at the front of the file, in cleartext, inside a bounded navigation core of at most 2 MiB. The core is typically a few hundred kilobytes, and the seek index dominates it.

A client that fetches one small byte range from the head of the file can display title, author, cover art, duration, and the full chapter list. It can also compute the byte offset of any playback position. It does all of this before it has downloaded or decrypted a single audio frame.

Bulk text data (transcript and sync-map chunk bodies) lives in a chunk-data region *after* the audio payload. The head-resident directories address it. This keeps the navigation core small whatever the transcript size. Clients fetch chunks by ranged reads, exactly as they fetch audio.

The second is **payload opacity**. The audio section is a flat sequence of length-prefixed Opus packets. The container depends on no structure inside it. Encryption, when present, applies to packet payloads only. Every length field, timestamp, and index stays in cleartext, so seeking and duration logic are identical for protected and unprotected files.

All multi-byte integers are little-endian. All sections begin on 8-byte boundaries. Every section carries a 4-byte type tag, a 32-bit flags field, and a 64-bit length, so old readers can skip unknown section types. This is the standard extensibility discipline. This section describes the format at design level. The normative byte-offset reference is Addendum A, a separate document.

### 4.2 Section-by-section specification

**Header (fixed 64 bytes).** The header holds:

- the magic number (`LFAC`) and the format major/minor version;
- file flags (bit 0: payload encrypted; bit 1: transcript present; bit 2: reserved for a future multi-stream revision, always 0 in version 1.0; bit 3: sync map present);
- the codec ID of the payload (0x01 = Opus under the Section 3 profile), the channel count, and pre-skip;
- total duration in milliseconds;
- the byte offsets of the seek index, the audio payload, and the footer;
- the byte offset of the first section (0x40 in practice, explicit so a future minor revision can grow the fixed header);
- the per-file encryption nonce (zero when the payload is cleartext);
- a CRC-32 of the header itself.

With the four offsets, a reader learns the complete file geography from one 64-byte read.

**Metadata block.** A key-value structure, CBOR-encoded. It carries title, subtitle, authors, narrators, publisher, language, ISBN and other identifiers, publication date, series information, description, and cover art (JPEG or embedded reference by hash). It also carries the loudness triple from Section 3 and an optional playback-speed hint range that clients may use to bound their speed controls. The block is capped at 256 KiB. The cap includes the embedded cover thumbnail, which is itself limited to 32 KiB. This keeps head-of-file fetches small. Full-resolution cover art is stored in the footer. The metadata block describes it by length and hash, and a client finds it by reading the footer.

**Chapter table.** An array of chapter records. Each holds the exact start time (ms), the title (UTF-8), and the index of the seek-index entry covering that start. A chapter jump is one index lookup, one ranged read, and a sub-quantum decode-discard to the exact boundary. Nothing is scanned. Chapter boundaries are preserved exactly and are not moved to the seek grid. A depth field per record expresses nested section/part hierarchy.

**Transcript index.** When present, the transcript is stored as per-chapter chunks, each independently compressed (zstd). A chunk contains timestamped text spans, `{start_ms, end_ms, text}`, at sentence granularity. Word-level timing can be nested inside spans.

The head-of-file section holds only a compact directory that maps chapter number to chunk byte range. The chunk bodies live in a dedicated chunk-data region *after* the audio payload, so that arbitrarily large transcripts never inflate the navigation structures a client must reach quickly. A client fetches only the chunk for the chapter in view: one ranged read against a directory-supplied offset, exactly as for audio.

A 10-hour book's transcript compresses to roughly 200-400 KB at sentence granularity. Word-level timing roughly doubles that, for some 400-800 KB in all, because the timing varints compress far worse than the prose they annotate. Per-chapter chunking keeps any single fetch to a few tens of kilobytes. The transcript enables tap-word-to-seek, read-along highlighting, and in-book text search with no server round trip.

**Sync map (optional).** The transcript index correlates audio with the file's *own* text. The sync map correlates audio with *external* text editions of the same work. It is the mechanism behind Whispersync-style position handoff between an audiobook and a separately owned ebook, and behind immersion reading (simultaneous playback with ebook highlighting).

The section is a set of per-edition maps. An `edition_id` record identifies each one. It names the target edition (ISBN or platform identifier), its locator scheme (0x01 = EPUB CFI; 0x02-0x7F reserved for open schemes, 0x80-0xFF for private/proprietary ones), and a content-hash of the edition text the map was aligned against. The hash lets clients detect that a corrected ebook edition has invalidated the map.

Each map is an ordered array of anchor records `{audio_ms, locator, flags}` at sentence granularity. Paragraph granularity is permitted as a compact fallback. Maps are chunked per chapter and zstd-compressed exactly like the transcript: a head-resident per-chapter directory, with chunk bodies in the post-payload chunk-data region. Clients fetch only the chapters in use.

Anchor flags mark divergence between editions. `AUDIO_ONLY` spans cover narrator introductions and production credits. `TEXT_ONLY` spans cover footnotes, appendices, and front matter absent from the recording. Position translation must clamp across these spans and must not interpolate through them.

At sentence granularity a 10-hour book carries roughly 10,000 anchors per edition, which is tens of kilobytes compressed. Carrying maps for two or three editions is negligible against the payload. Position translation is deliberately fuzzy at the edges. The defined client rule is *nearest preceding anchor, clamped across flagged gaps*. It lands the user at the correct sentence. It does not promise word-exactness between editions that legitimately differ.

**Seek index.** A dense array that maps time to byte position. It has one entry per fixed time quantum (default 2 000 ms), and each entry is a fixed 12-byte record. An entry points at the *decode-start* packet for its nominal time. That is the target packet minus a short pre-roll (4 packets, 80 ms) that lets the Opus decoder converge. The entry also holds that packet's exact timestamp and the pre-roll count.

Decode-start addressing matters because payload records are length-prefixed and can only be walked forward. An entry that pointed at the target packet itself would leave no way to reach the pre-roll before it. So a seek is: index lookup, one ranged read, decode forward, discard output until the requested time.

Two seconds of granularity is imperceptible for spoken content and keeps the index tiny. A 10-hour book needs 18 001 entries, about 216 KB. The index is stored uncompressed at fixed width on purpose, so that lookup is a pure index computation. A client can fetch exactly the 12 bytes that cover any position, even over the network.

**Audio payload.** The bulk of the file. It is a flat sequence of records, each `{uint16 length | packet bytes}`. The packet bytes are one Opus packet containing exactly one 20 ms frame. That profile restriction makes timestamps implicit. The packet is encrypted under the Section 5 scheme when the header's encryption flag is set.

Every record advances program time by the same fixed step, so the payload is strictly contiguous in time and the seek index supplies the anchor points. There are no per-packet headers beyond the length prefix. At 20 ms per packet the framing overhead is 0.8 kbps, 5 % of a 16 kbps stream. That is more than Ogg spends on the same packets (about 0.6 kbps at one page a second). The fixed two-byte length is the price of the simplest possible record walk.

**Footer.** The footer holds:

- a section-table backup (type, offset, and length of every section), for recovery if the head of the file is damaged;
- a whole-file checksum covering everything up to the footer itself, plus per-section checksums (xxHash64);
- full-resolution cover art, if deferred from the metadata block;
- an optional precomputed waveform-overview array (one amplitude byte per 5 seconds), so applications can render scrubber waveforms instantly.

### 4.3 Streams and editions

Format version 1.0 is single-stream on purpose. There is one payload per file, and the pipeline (Section 6) emits one file per title-bitrate combination. It does not ship fat files to clients.

Header flag bit 2 is *reserved* for a future multi-stream revision: a single file carrying multiple payloads that share one set of navigation structures. The motivating uses are multiple bitrates in one archival master, or an original-plus-descriptive-audio edition. The intended forward path is a stream-table section plus additional payload sections under new tags. Version 1.0 readers would skip those by the ordinary unknown-section rule. Until a revision defines that layout, the flag must stay clear, and files that set it are non-conforming (Addendum A.2).

## 5. The encryption layer

### 5.1 Scheme

DRM in LFAC is packet-payload encryption inside an otherwise unmodified container. This is the same architectural position as Common Encryption (CENC) in MP4, chosen for the same reasons:

- The format specification stays open and freely implementable.
- Protection schemes can evolve without a format revision.
- The protected and unprotected variants of a file are the same length, with every offset, index, and timestamp byte-identical.

The variants differ only in the payload bytes, the protection fields, and the footer's checksum values, plus the transcript and sync chunk bodies where the publisher has elected to encrypt them. The protection fields are the header's flag, nonce, and CRC, plus the key slots of a fixed-size protection section, which is present but zeroed in unprotected files.

The cipher is AES-128 in CTR mode. Each packet is encrypted independently. The 16-byte counter block is the per-file 8-byte nonce (stored cleartext in the header), concatenated with the packet's 48-bit sequence number and a 16-bit intra-packet block counter.

Per-packet independence is what makes random access work. A client seeking to hour seven decrypts the packets at that position directly, with no chaining state from earlier in the file. CTR mode also adds zero bytes, so protected and unprotected files have identical sizes and identical seek indexes.

The profile permits **subsample encryption** as an optimization: encrypting only the first N bytes of each packet payload (default: all, minimum: 16). A packet shorter than N is encrypted in full. DTX comfort-noise updates can be a byte or two. Opus packets front-load their most essential prediction parameters, so partial encryption makes the audio unusable while it cuts client decrypt cost on very constrained hardware. Full or partial, the pattern is declared once in the header.

What is *never* encrypted: the header, metadata, chapter table, transcript index, seek index, packet length prefixes, and footer. Leaving the transcript index clear is a policy decision. Publishers who consider the transcript itself protected content may set a per-section encryption flag for it. This is what preserves G4 and G5. Library browsing, previews of file structure, duration display, and seek computation all work without a license.

### 5.2 Keys and key management

Each protected file references its content key by a 16-byte **key ID** stored in the header. The content key itself never appears in the file or on the CDN. A key management service (KMS) generates and stores it at packaging time.

Key granularity is a business decision. The format supports two levels:

- One key per title. This is the simplest.
- One key per chapter. The header then carries a key-ID table indexed by chapter. This enables chapter-level free previews and per-chapter rental without re-packaging.

Encrypted transcript and sync-map chunks follow the same mapping: chapter *k*'s text is under chapter *k*'s key. A license's text access therefore always coincides exactly with its audio access. A chapter-one preview exposes chapter-one text only, and a per-chapter rental carries its own read-along text.

The **license server**, with the KMS behind it, is the one security-sensitive trust domain in the whole architecture. It is the only place raw key material exists server-side, and the only key-handling component exposed to untrusted requests. The platform's other stateful services (commerce, catalog, position sync) are ordinary web services that never see a key.

The license server's contract works like this:

1. A client presents a key ID, an account credential, and a device identity. Ideally the identity is a key attestation from the platform keystore: Android Keystore, Apple Secure Enclave, or a software fallback on open platforms.
2. The server checks entitlement against the commerce system: ownership, active rental, library loan, device-count limits.
3. The server returns the content key wrapped (encrypted) to that device's public key, together with a **policy blob**: license expiry time, offline-persistence allowance and duration, and a revocation-check interval.
4. The client stores the wrapped key in the platform keystore. The raw content key exists in application memory only during playback.

Rentals and library lending fall out of the policy blob. An expired license fails to unwrap. The file is still on disk, and it becomes playable again the moment a new license is granted, with no re-download. Revocation (refunds, account compromise) is enforced at the next license renewal. The policy blob's renewal interval bounds the revocation latency. The deployment chooses its point on the trade-off between offline tolerance and revocation latency.

### 5.3 Threat model and its limits

The scheme prevents three things: playback of casually shared files (no license, no key), playback after a rental or loan expires, and use beyond the device-count policy. It raises the cost of bulk extraction from "copy a file" to "reverse-engineer a client or compromise a device keystore."

It does not and cannot prevent three other things:

- Capture of decoded PCM. This is the analog/digital hole: any playing device can be recorded.
- Extraction of content keys from a compromised or rooted device.
- A determined attacker reverse-engineering client key handling. This has been the fate of every consumer audio DRM to date, including Audible's AAX, whose per-account activation bytes were derived years ago.

Software keystores on open platforms provide obfuscation and no real security.

One more boundary. CTR gives confidentiality only, and the file's checksums are non-cryptographic. The format detects corruption. It does not detect tampering. That malleability is irrelevant to the casual-sharing goal, but it rules the scheme out as any form of content authentication.

LFAC's DRM should therefore be deployed, priced, and legally framed as *business-policy enforcement against casual infringement*. It is no cryptographic guarantee against copying. The format's contribution is to make this layer cheap, optional, and cleanly separable, without overclaiming its strength.

## 6. The server-side production pipeline

The pipeline turns a publisher's delivery into distribution-ready LFAC files. It is a batch system with no latency constraint. Every stage spends server-side effort once, so that no client ever repeats it.

### 6.1 Ingest

The input is the publisher master, typically per-chapter WAV or FLAC at 44.1/48 kHz, plus a manifest. The manifest holds title metadata, chapter titles and ordering, cover art, and optionally a text manuscript or an existing transcript.

Ingest validates and normalizes. It checks sample-rate and channel conformance, concatenates the chapter files into one canonical timeline, trims silence padding at chapter joins, and checksums the source for provenance. It rejects defective masters here, with machine-readable reports, because every later stage assumes a clean timeline. Defects include clipping, dropouts, DC offset, and chapter counts that do not match the manifest.

### 6.2 Analysis pass

One pass over the full program produces the maps that drive encoding and packaging:

- a speech/mixed/music segment-class map, from voice-activity and music detection over 1-second windows, smoothed to avoid mode-flapping;
- a silence/pause map, which is exported in the footer;
- integrated loudness, loudness range, and true peak per BS.1770;
- if no transcript was supplied, an automatic speech-recognition pass that produces a sentence-timestamped transcript, with word timings where confidence permits.

If a manuscript was supplied, forced alignment against the audio yields a better transcript than raw ASR. This is the recommended path for audiobooks.

The same forced-alignment machinery does a second job. When the publisher also supplies external edition texts (an EPUB of the print edition, for instance), aligning each edition against the audio timeline emits a per-edition sync map (Section 4.2) as a further packaging input. The map records the edition identifier, the locator scheme, the edition content-hash, and the flagged audio-only/text-only divergence spans wherever alignment confidence collapses over a region.

The analysis artifacts are stored alongside the source. Re-encodes (new bitrates, profile updates) reuse them without re-analysis. A corrected ebook edition triggers only a re-alignment and a re-package, never a re-encode.

### 6.3 Encode pass

The second pass encodes the timeline through libopus under the Section 3 profile. It switches mode, bandwidth, and target bitrate per the segment-class map. It applies the gain normalization implied by the loudness measurement. The output is the raw packet sequence plus a packet-timestamp log that packaging consumes.

There is one encode job per target bitrate. A typical catalog ships two: a standard ~16 kbps narration profile, and a ~32 kbps "high" profile for mixed content or premium tiers.

### 6.4 Packaging

The packager assembles the container in this order:

1. It writes the header with placeholder offsets.
2. It serializes metadata, validating size caps and generating the cover thumbnail.
3. It reserves the protection section: scheme *none*, key slots zeroed, sized for the deployment's key-granularity choice. The Section 6.5 stage fills it in place.
4. It builds the chapter table.
5. It writes the per-chapter transcript and sync-map directories, chunk-compressing the bodies for the post-payload chunk-data region, with one sync map per supplied edition.
6. It constructs the seek index from the packet-timestamp log, with decode-start offsets and pre-roll counts. In each chapter record it stores the seek entry that covers the chapter's exact start time.
7. It lays down the payload.
8. It appends the chunk-data region.
9. It computes the footer checksums and the waveform overview.
10. It backpatches the header offsets and the directory chunk offsets.

The output of packaging is the canonical *unprotected* file. Its checksums are the identity of the release.

### 6.5 Protection (optional)

For titles that need DRM, a separate final stage does the following:

1. It requests a content key, or per-chapter keys, from the KMS.
2. It streams through the canonical file and encrypts packet payloads in place under the Section 5 scheme.
3. It fills the reserved protection section with the scheme and key IDs.
4. It writes the header nonce and sets the encryption flag.
5. It recomputes the header CRC and the footer's checksum values.

Nothing moves. Every section offset, the chapter table, the seek index, and the chunk directories are byte-identical to the unprotected canonical. The bytes that differ are exactly the payload, the protection fields, the checksums, and any transcript or sync chunk bodies the publisher elected to encrypt.

The KMS records which key ID maps to which key material and which title. The key never leaves the KMS except through the license server's wrapping path.

Protection is a pure post-process. The decision to sell a title DRM-free, or to change that decision, never touches encode or packaging. The one exception is a change of key *granularity*. That resizes the reserved section and so requires a re-package, though never a re-encode.

### 6.6 Publish

Files are uploaded to origin object storage under content-addressed (hash-derived) names. The catalog service is updated with file URLs, key IDs, duration, and sizes. CDN cache-control headers are set for immutable content, with `max-age` effectively infinite. A metadata correction produces a new file and a catalog repoint, never an in-place edit. Immutability is what lets the CDN layer be as dumb and as cacheable as possible.

## 7. Delivery

Delivery rests on one requirement: HTTP servers and CDNs that honor `Range` requests. Essentially all of them do. There is no manifest format, no segmenter, and no packaging on the fly. A "streaming" asset and a "download" asset are the same thing.

**Open.** A client opening a title requests the first 64 KB (`Range: bytes=0-65535`). For a typical file this covers the header, metadata with thumbnail, the chapter table, and the head of the seek index. The header's offsets tell the client exactly what further head ranges it needs, if any. Usually that is one more small request for the full seek index and the current chapter's transcript chunk.

**Stream.** Playback from position *t* takes three steps: a seek-index lookup, a byte offset from that lookup, and a ranged GET from that offset, read progressively. The client governs its own buffering, for example by requesting 2 MB windows and refilling at half-empty. A seek is a new ranged GET. The abandoned connection costs nothing server-side. Ranges are ordinary cacheable GETs, so CDN edge caches serve popular titles almost entirely. A title's first minutes are the most-fetched ranges and naturally get the best cache locality.

**Download.** Offline is a plain full-file GET of the *same URL*, resumable via ranges. The downloaded file is bit-identical to the streamed one. The client's storage layer and playback layer meet at the same container parser.

**Previews.** Two mechanisms combine. Cleartext navigation means any client can show the full structure before purchase. For the audio, the publisher either ships an unprotected preview file (the first chapter re-packaged) or, with per-chapter keys, grants a license scoped to chapter one of the protected file. There is no separate preview asset pipeline.

The contrast with video-style delivery is deliberate. HLS/DASH segmenting exists to serve adaptive bitrate switching and live edges. Spoken audio has neither need. At 16-32 kbps, even a poor mobile connection sustains real-time delivery with two orders of magnitude of headroom. Bitrate adaptation buys nothing. Dropping it removes manifests, segment storage overhead, and origin packagers from the architecture entirely.

## 8. The client

### 8.1 Open and render

On open (local file or URL), the client reads the 64-byte header and validates the magic, version, and CRC. It then reads metadata, chapters, and the seek index per the header offsets. It renders the UI from these structures alone: cover, title, chapter list, total duration, and scrubber. The scrubber shows the waveform overview if the footer has been fetched or the file is local. The restore position comes from the platform's sync service (Section 8.5), not from the file. Nothing so far required a license or an audio byte.

### 8.2 License acquisition

If the header's encryption flag is set, the client checks its keystore for a valid cached license for the file's key ID. On a miss or an expiry it calls the license server with the key ID, account token, and device attestation. It receives the wrapped key and policy blob and persists both in the platform keystore.

This is one round trip per title per policy interval. *When* it happens is client policy over the same call.

- The lazy default is to acquire at first play, not at download. This keeps bulk operations such as library restores and device migrations free of license traffic for titles that may never be opened.
- The offline case inverts the choice. A client bulk-downloading a library for a flight should pre-license at download, while connectivity lasts and where offline policy allows. It spends one round trip per title now to guarantee playback later. Acquired lazily, the first in-flight open would find no cached license and no network.

Both behaviors are the same license call. The server cannot tell them apart.

### 8.3 Playback and seeking

The playback engine is a short pipeline with six stages:

1. A ranged reader (network or file).
2. A packet framer for the length-prefixed records.
3. A decryptor (AES-CTR keyed per Section 5). It is a no-op pass-through for unprotected files.
4. The libopus decoder.
5. A gain stage that applies the stored loudness normalization and the user volume.
6. Platform audio output.

Decode cost is a few MHz of CPU. The read-ahead buffer dominates the memory footprint.

A seek to time *t* goes: index lookup, decode-start offset, ranged read from that offset, then decode forward and discard output until *t*. The entry's built-in pre-roll lets the decoder converge by then. Entries just after a chapter boundary carry a shorter pre-roll (Addendum A.11). The throwaway decode is at most one quantum plus the pre-roll. That is about two seconds of audio, or tens of milliseconds of CPU. Worst-case seek latency is therefore one HTTP round trip. On a local file it is effectively instant.

**Variable speed** is ubiquitous for this content. The client implements it as post-decode time-stretch (WSOLA or phase-vocoder on the PCM). The profile contributes indirectly in two ways. The packager's silence map ships in the file as a pause map (Addendum A.13 record 0x06). The client can therefore implement "smart speed", which compresses pauses more aggressively than speech, from stored metadata. It does not re-detect silence at play time. The metadata block's speed-hint range also lets publishers bound speeds for performance-critical content such as drama and poetry.

**Transcript features** use the chapter-chunked transcript: read-along highlighting driven by the current timestamp, tap-a-sentence-to-seek, and offline in-book search. Each is a local lookup with no server involved.

### 8.4 Offline and lifecycle

A downloaded protected title plays offline for as long as the cached license's policy allows. The client refreshes licenses opportunistically when online. When a rental or loan expires, the license fails and the client surfaces re-acquisition. The file itself is retained, subject to storage policy, so a renewal is playable instantly. On sign-out or revocation the client destroys its keystore entries. Files without reachable keys are inert.

### 8.5 Position sync and cross-edition handoff

Resume position, per-device furthest point, and bookmarks live in a lightweight platform sync service keyed by (account, title). The client reports position on pause, at intervals, and on exit. On open it reconciles with a "furthest position wins, with confirmation on large jumps" rule.

This is outside the file on purpose. A mutable, per-user concern must not touch an immutable, shared artifact. But the *format's* stable time base is what makes cross-device and even cross-bitrate resume exact. That time base is milliseconds from program start, and it is invariant across bitrate variants of a title because packaging preserves the timeline.

When the file carries a sync map (Section 4.2) and the platform knows the account holds a mapped external edition, the same service supports Whispersync-style handoff between listening and reading. The design principle is that *the file provides the dictionary; the service provides the memory*. The sync map is the static, shipped-once translation table. Ownership, position state, and conflict resolution stay platform concerns.

Each client reports positions in its native coordinate, tagged with the coordinate system used. The audio app reports an `audio_ms`. The reading app reports an edition locator. On open, a client fetches the latest position whatever its origin. If the position is in the other coordinate, the client translates it locally through the sync map's *nearest preceding anchor, clamped across flagged gaps* rule. Reconciliation then proceeds under the ordinary furthest-position-wins policy, comparing positions after translation into a common coordinate.

The service itself never parses sync maps and never translates. It stores tagged opaque positions. That keeps it as thin as before and keeps every format-aware operation in the clients.

Immersion reading (simultaneous audio playback with live ebook highlighting) is the same machinery driven continuously instead of at handoff. The reading surface subscribes to the player's `audio_ms` clock and runs the translation per sentence. That is a pure local lookup. It needs no network once both artifacts are present.

One practical caveat carries over from Section 4.2: edition agreement bounds translation quality. Across flagged `AUDIO_ONLY`/`TEXT_ONLY` gaps, and between abridged and unabridged editions, handoff degrades gracefully to the nearest shared anchor. Clients should show the small jump openly and not pretend exactness. Users already accept this behavior from commercial implementations of the feature.

## 9. Comparison with existing formats

**M4B (AAC in MP4)** established chaptered audiobooks. It inherits MP4's video-oriented complexity and offers no transcript story. It typically ships at 3-6× the bitrate, more than narration needs. It scatters navigation data in ways that complicate progressive open.

**AAX (Audible)** demonstrates the commercial pattern LFAC generalizes: encrypted AAC in a customized MP4 with audiobook metadata. But it is proprietary and single-vendor, and its account-keyed protection was reverse-engineered long ago, which illustrates Section 5.3's threat model in practice. Its companion Whispersync feature is the model for the Section 4.2 sync map, with one difference. AAX keeps the audio-text alignment entirely inside a closed cloud service. LFAC ships the alignment data in the file and leaves only per-user position state to the platform.

**Ogg Opus** provides the right codec in a real-time-oriented container. It has page-based framing, which costs slightly less than LFAC's per-record length and gives no fixed place to put an index. It has no native chapter, transcript, or loudness structures beyond tags. It seeks by bisection search, with no index. It is workable, but every gap is exactly what a long-form profile wants filled.

**HLS/DASH audio** solves problems spoken audio does not have (adaptive bitrate, live), at the cost of manifests, segment sprawl, and origin packagers. Its CENC layer, however, is the direct model for LFAC's encryption architecture.

LFAC's position: Ogg Opus's codec economics, M4B's chaptered-book ergonomics, CENC's encryption architecture, and none of the video-inherited machinery.

## 10. Conclusion

The design keeps returning to three separations.

**Codec from container.** Adopting Opus buys fifteen years of speech-coding engineering and universal decoder support. It reserves novelty for the places where spoken-word content really is different: structure, navigation, transcripts, and the encode-once economics of two-pass offline optimization.

**Protection from format.** Packet-payload encryption with cleartext navigation makes DRM a removable post-process and a business decision. It stops being an architecture. It also permits the plain framing of Section 5.3.

**Infrastructure from intelligence.** An immutable file whose head answers every navigational question lets the entire delivery tier be static HTTP with byte ranges, stateless from origin object storage to the client.

Security sensitivity concentrates in exactly two places: the KMS/license-server trust domain and the client's keystore handling. The platform's remaining stateful services (catalog, commerce, position sync) are ordinary web services that never touch key material.

The result, for a 10-hour audiobook, is a 55-90 MB file that:

- opens to a fully rendered book after one 64 KB fetch;
- is seekable anywhere after one further 12-byte read;
- becomes searchable chapter by chapter as transcript chunks arrive from the tail of the file (immediately, when the file is local);
- streams or downloads from any CDN;
- plays on fixed-point embedded decoders;
- carries its protection, when it carries any, in a layer that can be audited, replaced, or switched off in place.
