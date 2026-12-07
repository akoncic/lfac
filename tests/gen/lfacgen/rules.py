# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""A copy of A.15's Needs column, and what follows from it.

The generator computes which rules must come back "not evaluated" for an
invalid file, from the rules listed as failing.
Nobody writes that second set by hand. This is the copy of the column it
is computed from. If A.15 changes, this changes with it.
"""

# Rule -> the rules it needs, as A.15's table lists them. The two
# conventions that A.15 does not repeat in the table are applied below.
NEEDS = {
    "HDR-MAGIC-VERSION": [],
    "HDR-CRC-VARIANT": [],
    "HDR-CODEC-CHANNELS": [],
    "HDR-FLAG-RESERVED": [],
    "HDR-PRESKIP-LATTICE": [],
    "HDR-CORE-BOUND": [],
    "SECT-FRAMING-BOUNDS": [],
    "HDR-OFFSETS": [],
    "HDR-FLAGS-SECTIONS": [],
    "SECT-ORDER": [],
    "SECT-ALIGN": [],
    "SECT-SFLAGS-COMPRESS": [],
    "PROT-SFLAGS-SECTION": [],
    "RESERVED-ZERO": [],               # by part
    "TEXT-UTF8": [],                   # by part
    "META-WELLFORMED": [],
    "META-CBOR-DETERMINISTIC": ["META-WELLFORMED"],
    "META-BODY-CAP": [],               # by part
    "META-KEYS-VALID": ["META-WELLFORMED"],
    "META-COVER-REF": ["META-WELLFORMED", "FOOTER"],
    "PROT-FIELDS-VALID": [],
    "PROT-KEYCOUNT": ["PROT-FIELDS-VALID", "CHAP-RECORDS-VALID"],
    "PROT-SCHEME-FLAG": ["PROT-FIELDS-VALID"],
    "CHAP-RECORDS-VALID": [],
    "CHAP-SEEK-ENTRY": ["CHAP-RECORDS-VALID", "SEEK-QUANTUM-VALID"],
    "SEEK-QUANTUM-VALID": [],
    "SEEK-BODY-CONSISTENT": ["SEEK-QUANTUM-VALID"],
    "SEEK-ENTRY-EXACT": ["SEEK-BODY-CONSISTENT", "AUDI-RECORDS-TILE", "CHAP-RECORDS-VALID"],
    "SEEK-PKTOFF-BOUNDS": ["SEEK-BODY-CONSISTENT"],
    "AUDI-RECORDS-TILE": [],
    "AUDI-PLEN-NONZERO": [],
    "AUDI-FRAME-DURATION": ["AUDI-RECORDS-TILE"],
    "AUDI-CHAPTER-INDEPENDENT": ["AUDI-FRAME-DURATION", "CHAP-RECORDS-VALID"],
    "HDR-DURATION-RECORDS": ["AUDI-RECORDS-TILE"],
    "TRSC-DIR-VALID": ["CHAP-RECORDS-VALID"],
    "SYNC-EDITION-COUNT": [],
    "SYNC-DESCRIPTOR-WALK": ["CHAP-RECORDS-VALID"],
    "CDAT-CHUNK-LEN": ["TRSC-DIR-VALID", "SYNC-DESCRIPTOR-WALK"],
    "CDAT-CHUNK-BOUNDS": ["TRSC-DIR-VALID", "SYNC-DESCRIPTOR-WALK"],
    "CDAT-CHUNK-ORDER": ["CDAT-CHUNK-BOUNDS"],
    "CHUNK-ENC-CONJUNCTION": ["CDAT-CHUNK-BOUNDS"],
    "CHUNK-ZSTD-FRAME": ["CDAT-CHUNK-BOUNDS", "CDAT-CHUNK-LEN"],
    "CHUNK-VARINT-BOUND": ["CHUNK-ZSTD-FRAME"],
    "CHUNK-STREAM-VALID": ["CHUNK-VARINT-BOUND"],
    "FOOT-RECORDS-TILE": [],
    "FOOT-END-RECORD": [],
    "FOOT-HASH": ["FOOT-END-RECORD"],
    "FOOT-RECORD-LENGTHS": ["FOOTER"],
    "FOOT-RECORD-ORDER": ["FOOTER"],
    "FOOT-TABLE-SCOPE": ["FOOTER", "FOOT-RECORD-LENGTHS"],
    "FOOT-FILE-HASH": ["FOOTER", "FOOT-RECORD-LENGTHS", "FOOT-TABLE-SCOPE"],
    "FOOT-SECTION-HASH": ["FOOTER", "FOOT-RECORD-LENGTHS", "FOOT-TABLE-SCOPE"],
    "FOOT-WAVEFORM-COUNT": ["FOOTER"],
    "FOOT-SAMPLES-RANGE": ["FOOTER", "FOOT-RECORD-LENGTHS", "AUDI-RECORDS-TILE"],
    "FOOT-SAMPLES-DURATION": ["FOOTER", "FOOT-RECORD-LENGTHS"],
    "FOOT-PAUSEMAP-ORDER": ["FOOTER", "FOOT-RECORD-LENGTHS"],
}
assert len(NEEDS) == 56

# "Footer" in the column stands for these three together.
FOOTER = ("FOOT-RECORDS-TILE", "FOOT-END-RECORD", "FOOT-HASH")

# Every rule needs HDR-MAGIC-VERSION. Every rule that reads past the
# 64-byte header also needs SECT-FRAMING-BOUNDS, which is every rule
# except these. The by-part rules have a header part that needs nothing,
# so as whole rules they are evaluated whenever the magic is good.
NO_FRAMING_NEEDED = frozenset([
    "HDR-MAGIC-VERSION", "HDR-CRC-VARIANT", "HDR-CODEC-CHANNELS", "HDR-FLAG-RESERVED",
    "HDR-PRESKIP-LATTICE", "HDR-CORE-BOUND", "SECT-FRAMING-BOUNDS",
    # By part, with a header part that needs nothing: evaluated whenever
    # the magic is good.
    "RESERVED-ZERO",
])

# The rules by the part of the format they check. Each test module makes
# sure its own group has an invalid file for every rule in it.
GROUPS = {
    "container": ["SECT-FRAMING-BOUNDS", "FOOT-RECORD-ORDER", "HDR-MAGIC-VERSION", "HDR-CRC-VARIANT",
           "HDR-CODEC-CHANNELS", "HDR-OFFSETS", "HDR-FLAG-RESERVED", "HDR-FLAGS-SECTIONS",
           "HDR-PRESKIP-LATTICE", "HDR-CORE-BOUND", "HDR-DURATION-RECORDS", "SECT-ORDER",
           "SECT-ALIGN", "SECT-SFLAGS-COMPRESS", "PROT-SFLAGS-SECTION", "RESERVED-ZERO",
           "AUDI-PLEN-NONZERO", "AUDI-RECORDS-TILE", "SYNC-DESCRIPTOR-WALK",
           "SYNC-EDITION-COUNT", "FOOT-RECORDS-TILE", "FOOT-END-RECORD", "FOOT-HASH",
           "FOOT-TABLE-SCOPE", "FOOT-FILE-HASH", "FOOT-SECTION-HASH", "FOOT-RECORD-LENGTHS",
           "FOOT-WAVEFORM-COUNT", "FOOT-SAMPLES-RANGE", "FOOT-SAMPLES-DURATION",
           "FOOT-PAUSEMAP-ORDER"],
    "metadata": ["META-WELLFORMED", "META-CBOR-DETERMINISTIC", "META-BODY-CAP", "META-KEYS-VALID",
           "META-COVER-REF", "PROT-FIELDS-VALID", "PROT-KEYCOUNT", "PROT-SCHEME-FLAG",
           "TEXT-UTF8"],
    "navigation": ["CHAP-RECORDS-VALID", "CHAP-SEEK-ENTRY", "SEEK-QUANTUM-VALID",
           "SEEK-BODY-CONSISTENT", "SEEK-ENTRY-EXACT", "SEEK-PKTOFF-BOUNDS"],
    "audio": ["AUDI-FRAME-DURATION"],
    "chapter-starts": ["AUDI-CHAPTER-INDEPENDENT"],
    "text": ["TRSC-DIR-VALID", "CDAT-CHUNK-BOUNDS", "CDAT-CHUNK-ORDER", "CDAT-CHUNK-LEN",
           "CHUNK-ZSTD-FRAME", "CHUNK-STREAM-VALID", "CHUNK-VARINT-BOUND"],
    "protection": ["CHUNK-ENC-CONJUNCTION"],
}

# Rules that read bytes which are ciphertext in a protected file. Without
# keys they are not evaluated (A.15: "keys").
NEEDS_KEYS = frozenset(["AUDI-FRAME-DURATION", "AUDI-CHAPTER-INDEPENDENT"])

# Rules that read inside chunks. They need keys only when some chunk is
# ciphertext: the file is protected and a section elected chunk encryption
# (A.8). CHUNK-VARINT-BOUND follows through its Needs.
NEEDS_KEYS_FOR_CHUNKS = frozenset(["CHUNK-ZSTD-FRAME", "CHUNK-STREAM-VALID"])

# Every rule lfacconform implements.
ALL = frozenset(r for group in GROUPS.values() for r in group)


def not_evaluated(failed, rules, has_sync=False, encrypted_without_keys=False,
                  ciphertext_chunks=False):
    """The rules that must come back not evaluated, given the ones that
    failed. `rules` is the set that exists. A needed rule that does not
    exist yet blocks nothing.

    has_sync says whether the file has a SYNC section, which matters to one
    by-part rule: TEXT-UTF8 is not evaluated only when none of its parts
    can be, and edition_id is a part that exists only with SYNC.

    This covers two of A.15's three reasons: a rule it needs failed, and
    keys were not supplied. A missing required section is the fixture's to
    state.
    """
    failed = set(failed)
    blocked = set()
    if encrypted_without_keys:
        blocked |= NEEDS_KEYS & set(rules)
    if ciphertext_chunks:
        blocked |= NEEDS_KEYS_FOR_CHUNKS & set(rules)

    def needs(rule):
        out = [] if rule == "HDR-MAGIC-VERSION" else ["HDR-MAGIC-VERSION"]
        if rule not in NO_FRAMING_NEEDED:
            out.append("SECT-FRAMING-BOUNDS")
        for n in NEEDS[rule]:
            out += FOOTER if n == "FOOTER" else [n]
        return [n for n in out if n in rules]

    def out(rule):
        return rule in failed or rule in blocked

    def text_utf8_blocked():
        # By part. META text needs META-WELLFORMED, chapter titles need
        # CHAP-RECORDS-VALID, edition_id needs SYNC-DESCRIPTOR-WALK. Chunk
        # text needs CHUNK-STREAM-VALID, which is out whenever the chapter
        # part is, so it never changes the answer.
        meta_part = "META-WELLFORMED" in rules and not out("META-WELLFORMED")
        chap_part = "CHAP-RECORDS-VALID" in rules and not out("CHAP-RECORDS-VALID")
        sync_part = has_sync and not out("SYNC-DESCRIPTOR-WALK")
        return not (meta_part or chap_part or sync_part)

    changed = True
    while changed:                       # the dependency is transitive
        changed = False
        for rule in rules:
            if out(rule):
                continue
            if any(out(n) for n in needs(rule)) or (
                    rule == "TEXT-UTF8" and text_utf8_blocked()):
                blocked.add(rule)
                changed = True
    return blocked
