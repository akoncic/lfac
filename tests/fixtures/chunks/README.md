# Compressed chunk fixtures

Nine zstd frames. Six are the transcript and sync chunks of the small book that
`tests/gen/book.py` defines. Three more exist for the golden files. Files built from them
are the basis of the text tests and of the golden files.

They are checked in, and not made by the tests, for the same reason the Opus packets are.
Compressed output depends on the zstd version and level. A golden file that recompressed
its chunks would change whenever either did.

## What is in them

`book.py` holds the spans and anchors. A test checks that each file here still decompresses
to exactly what `book.py` says, so the two cannot drift apart unnoticed.

| File | Bytes | Decompressed | SHA-256 |
|---|---|---|---|
| `sync-0-1.zst` | 49 | 62 | `def058f545b6bcb6d57058ab5a81e6027c36d2a1a239710827f6be01ed1be49c` |
| `sync-0-2.zst` | 38 | 29 | `6b146673b646437fdd9dd89bb777dd268d29ee9cfeff19867b0a391c82e65e4f` |
| `sync-0-3.zst` | 22 | 13 | `69b7620c018e876fc1855a06e5489c40b4bf92d38e878b4440267e5e39fcc424` |
| `sync-1-1.zst` | 24 | 15 | `a52e9504b9d233e8caee42748175255c56f7e7cc838c4757e133c5ef32e69664` |
| `trsc-1.zst` | 109 | 100 | `4b5d15982acc587a6dd3f6ff902d678e8dc90a0ec3037c1a452ab0fee1a75447` |
| `trsc-2.zst` | 113 | 104 | `49e94dd3a8d7b9a1f089ce74d9837c0c94067601c8b5cfbe0b0ad89db6c934f2` |
| `trsc-s-1.zst` | 68 | 59 | `017cc47e47a53291f622a1b6281be6e7538d27139890b21aa34e6a99acfa7aaa` |
| `trsc-s-2.zst` | 73 | 64 | `09615ca3f3478a0ed8e74dd46a2cf0a16d88921f30575f9110e04794511c24af` |
| `trsc-big.zst` | 1 247 002 | 1 500 006 | `0c36a1a3bc1f4e764e7cf1993e5fe2b936eac053b30b60027f158a96531493a5` |

`trsc-k` is chapter k's transcript chunk. `sync-e-k` is edition e's chunk for chapter k.
`trsc-s-k` is the same transcript at sentence granularity, with no word timing. `trsc-big`
is one span of 1.5 MB of generated ASCII: it compresses to more than 1 MiB, which puts an
encrypted chunk across a keystream segment boundary (A.8).
Most are larger than their content: at this size zstd stores the bytes raw and the frame
header is overhead.

## How they were made

    cd tests/gen && ../../.venv/bin/python book.py --write

with python-zstandard 0.25.0 (libzstd 1.5.7), level 19, a content size in
the frame header, no checksum and no dictionary ID. Running it again with another zstd
may give different bytes. That is a reason not to, once a golden file depends on these.
