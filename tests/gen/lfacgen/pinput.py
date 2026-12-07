# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Load and check a packaging input (docs/packaging-input.md).

Everything here is rejection class 1 (the input breaks the document) or
class 2 (a value does not fit its field), plus the class 3 checks that need
only the input and no layout. The checks that need the laid-out file are in
writer.py.

Where packaging-input.md leaves an edge to the reader, the choice made here
is the one the C writer makes too. Each is marked with a comment.
"""

import json
import math
import os
import re

from . import cbor, zframe
from .errors import RULE, SCHEMA, UNREPRESENTABLE, Rejected

U8, U16, U32, U64 = (1 << 8) - 1, (1 << 16) - 1, (1 << 32) - 1, (1 << 64) - 1

META_BODY_CAP = 262144      # A.5
COVER_THUMB_CAP = 32768     # A.5
CHUNK_LEN_CAP = 268435456   # A.8: comp_len and raw_len
WINDOW_CAP = 8388608        # A.8
MAX_EDITIONS = 127          # A.9

# Every key A.5 defines. An `extra` entry may not use one of these,
# cover_ref included, since the writer derives it.
A5_KEYS = frozenset([
    "title", "subtitle", "authors", "narrators", "publisher", "language", "ids",
    "pubdate", "series", "description", "cover_thumb", "cover_ref", "loudness",
    "speed_hint",
])

_HEX = re.compile(r"^[0-9a-f]*$")


def _schema(reason):
    return Rejected(SCHEMA, reason)


def _is_int(v):
    # bool is a subclass of int in Python. A JSON true is not an integer.
    return isinstance(v, int) and not isinstance(v, bool)


def _is_number(v):
    if not (_is_int(v) or isinstance(v, float)):
        return False
    try:
        # An integer too large for a double is not a number here, the same
        # as a float literal that overflows to infinity.
        return math.isfinite(float(v))
    except OverflowError:
        return False


def _obj(value, where, required, optional=()):
    """Check value is an object with only known keys. Returns it with null
    values dropped, since null and absent mean the same thing."""
    if not isinstance(value, dict):
        raise _schema("%s must be an object" % where)
    present = {k: v for k, v in value.items() if v is not None}
    for key in present:
        if key not in required and key not in optional:
            raise _schema("unknown key %s in %s" % (key, where))
    for key in required:
        if key not in present:
            raise _schema("missing required key %s in %s" % (key, where))
    return present


def _int(value, where, lo, hi_field):
    """An integer at least lo that fits its field. Below lo breaks the
    document (class 1). Above the field's range cannot be represented
    (class 2)."""
    if not _is_int(value):
        raise _schema("%s must be an integer" % where)
    if value < lo:
        raise _schema("%s is below %d" % (where, lo))
    if value > hi_field:
        raise Rejected(UNREPRESENTABLE, "%s does not fit its field" % where)
    return value


def _text(value, where, max_bytes=None):
    """A string that is valid UTF-8 with no leading byte-order mark
    (TEXT-UTF8). Returns its encoded bytes."""
    if not isinstance(value, str):
        raise _schema("%s must be a string" % where)
    try:
        encoded = value.encode("utf-8")
    except UnicodeEncodeError:
        # A lone surrogate from a JSON \u escape. It has no UTF-8 form.
        raise Rejected(RULE, "%s is not valid UTF-8 (TEXT-UTF8)" % where)
    if value.startswith("\ufeff"):
        raise Rejected(RULE, "%s starts with a byte-order mark (TEXT-UTF8)" % where)
    if max_bytes is not None and len(encoded) > max_bytes:
        raise Rejected(UNREPRESENTABLE, "%s is longer than %d bytes" % (where, max_bytes))
    return encoded


def _hex(value, where, digits=None):
    if not isinstance(value, str) or not _HEX.match(value) or len(value) % 2:
        raise _schema("%s must be lowercase hex" % where)
    if digits is not None and len(value) != digits:
        raise _schema("%s must be %d hex digits" % (where, digits))
    return bytes.fromhex(value)


class _Files:
    """Resolves the paths a packaging input names."""

    def __init__(self, directory):
        self.directory = directory

    def read(self, value, where):
        if not isinstance(value, str) or not value:
            raise _schema("%s must be a path" % where)
        if os.path.isabs(value):
            raise _schema("%s must be relative to the input directory" % where)
        try:
            with open(os.path.join(self.directory, value), "rb") as f:
                return f.read()
        except (OSError, ValueError):
            # ValueError: a path holding a NUL character.
            raise _schema("%s does not resolve" % where)


def _no_duplicate_keys(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise _schema("duplicate key %s" % key)
        seen[key] = value
    return seen


def _no_constants(name):
    # Python's json accepts NaN and Infinity. JSON does not have them.
    raise _schema("%s is not a JSON number" % name)


def load(directory):
    """Read <directory>/input.json and every file it names. Returns a plain
    dict of checked values, with file contents in place of paths."""
    try:
        with open(os.path.join(directory, "input.json"), "rb") as f:
            raw = f.read()
    except OSError:
        raise _schema("input.json not found")
    if raw.startswith(b"\xef\xbb\xbf"):
        raise _schema("input.json starts with a byte-order mark")
    try:
        doc = json.loads(raw.decode("utf-8"), object_pairs_hook=_no_duplicate_keys,
                         parse_constant=_no_constants)
    except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as e:
        raise _schema("input.json is not valid UTF-8 JSON: %s" % e)

    files = _Files(directory)
    top = _obj(doc, "input.json",
               required=("packaging_input_version", "header", "meta", "chapters", "audio",
                         "protection", "footer"),
               optional=("cover", "transcript", "sync"))
    if not _is_int(top["packaging_input_version"]) or top["packaging_input_version"] != 1:
        raise _schema("packaging_input_version must be 1")

    out = {}
    out["header"] = _header(top["header"])
    out["chapters"] = _chapters(top["chapters"])
    n_chapters = len(out["chapters"])
    out["meta"] = _meta(top["meta"], files)
    out["cover"] = files.read(top["cover"], "cover") if "cover" in top else None
    out["packets"] = _audio(top["audio"], files)
    out["transcript"] = (_transcript(top["transcript"], n_chapters, files)
                         if "transcript" in top else None)
    out["sync"] = _sync(top.get("sync", []), n_chapters, files)
    out["protection"] = _protection(top["protection"], n_chapters,
                                    out["transcript"] is not None, bool(out["sync"]))
    out["footer"] = _footer(top["footer"], files)
    return out


def _header(value):
    h = _obj(value, "header", required=("channels", "pre_skip", "duration_ms", "quantum_ms"))
    if not _is_int(h["channels"]) or h["channels"] not in (1, 2):
        raise _schema("header.channels must be 1 or 2")
    pre_skip = _int(h["pre_skip"], "header.pre_skip", 0, U16)
    if pre_skip % 960:
        raise _schema("header.pre_skip must be a multiple of 960")
    duration_ms = _int(h["duration_ms"], "header.duration_ms", 0, U64)
    quantum_ms = _int(h["quantum_ms"], "header.quantum_ms", 20, U32)
    if quantum_ms % 20:
        raise _schema("header.quantum_ms must be a multiple of 20")
    return {"channels": h["channels"], "pre_skip": pre_skip, "duration_ms": duration_ms,
            "quantum_ms": quantum_ms}


def _float_obj(value, where, keys):
    # A nested META object is given whole or not at all.
    o = _obj(value, where, required=keys)
    for key in keys:
        if not _is_number(o[key]):
            raise _schema("%s.%s must be a number" % (where, key))
    return {key: float(o[key]) for key in keys}


def _meta(value, files):
    keys = ("title", "subtitle", "publisher", "language", "pubdate", "description",
            "authors", "narrators", "ids", "series", "loudness", "speed_hint",
            "cover_thumb", "extra")
    m = _obj(value, "meta", required=(), optional=keys)
    out = {}
    for key in ("title", "subtitle", "publisher", "language", "pubdate", "description"):
        if key in m:
            _text(m[key], "meta." + key)
            out[key] = m[key]
    for key in ("authors", "narrators"):
        if key in m:
            if not isinstance(m[key], list):
                raise _schema("meta.%s must be an array" % key)
            for i, item in enumerate(m[key]):
                _text(item, "meta.%s[%d]" % (key, i))
            out[key] = list(m[key])
    if "ids" in m:
        if not isinstance(m["ids"], dict):
            raise _schema("meta.ids must be an object")
        # null means absent here as everywhere else.
        ids = {k: v for k, v in m["ids"].items() if v is not None}
        for k, v in ids.items():
            _text(k, "meta.ids key")
            _text(v, "meta.ids value")
        out["ids"] = ids
    if "series" in m:
        s = _obj(m["series"], "meta.series", required=("name", "index"))
        _text(s["name"], "meta.series.name")
        if not _is_number(s["index"]):
            raise _schema("meta.series.index must be a number")
        out["series"] = {"name": s["name"], "index": float(s["index"])}
    if "loudness" in m:
        out["loudness"] = _float_obj(m["loudness"], "meta.loudness",
                                     ("i_lufs", "lra", "tp_dbfs"))
    if "speed_hint" in m:
        out["speed_hint"] = _float_obj(m["speed_hint"], "meta.speed_hint", ("min", "max"))
    if "cover_thumb" in m:
        thumb = files.read(m["cover_thumb"], "meta.cover_thumb")
        if len(thumb) > COVER_THUMB_CAP:
            raise Rejected(RULE, "cover_thumb exceeds 32 768 bytes (META-BODY-CAP)")
        out["cover_thumb"] = thumb
    out["extra"] = _extra(m.get("extra", []))
    return out


def _extra(value):
    if not isinstance(value, list):
        raise _schema("meta.extra must be an array")
    seen = set()
    out = []
    for i, entry in enumerate(value):
        e = _obj(entry, "meta.extra[%d]" % i, required=("key", "value_cbor"))
        _text(e["key"], "meta.extra[%d].key" % i)
        if e["key"] in A5_KEYS:
            raise _schema("meta.extra key %s is defined by A.5" % e["key"])
        if e["key"] in seen:
            raise _schema("meta.extra key %s is given twice" % e["key"])
        seen.add(e["key"])
        encoded = _hex(e["value_cbor"], "meta.extra[%d].value_cbor" % i)
        try:
            cbor.check_untagged_item(encoded)
        except cbor.Tagged:
            raise Rejected(RULE, "meta.extra %s holds a CBOR tag (META-KEYS-VALID)" % e["key"])
        except cbor.NotWellFormed:
            raise Rejected(RULE, "meta.extra %s is not one well-formed CBOR item "
                                 "(META-WELLFORMED)" % e["key"])
        out.append((e["key"], encoded))
    return out


def _chapters(value):
    if not isinstance(value, list) or not value:
        raise _schema("chapters must be a non-empty array")
    out = []
    for i, entry in enumerate(value):
        c = _obj(entry, "chapters[%d]" % i, required=("start_ms", "depth", "title"))
        start_ms = _int(c["start_ms"], "chapters[%d].start_ms" % i, 0, U64)
        depth = _int(c["depth"], "chapters[%d].depth" % i, 0, U8)
        title = _text(c["title"], "chapters[%d].title" % i, max_bytes=U16)
        out.append({"start_ms": start_ms, "depth": depth, "title": title})
    return out


def _audio(value, files):
    a = _obj(value, "audio", required=("packets",))
    return files.read(a["packets"], "audio.packets")


def _chunks(value, where, n_chapters, files):
    if not isinstance(value, list):
        raise _schema("%s must be an array" % where)
    if len(value) != n_chapters:
        raise _schema("%s has %d entries for %d chapters" % (where, len(value), n_chapters))
    out = []
    for i, entry in enumerate(value):
        if entry is None:
            out.append(None)  # an all-zero descriptor (A.8)
            continue
        here = "%s[%d]" % (where, i)
        c = _obj(entry, here, required=("path", "raw_len"))
        raw_len = _int(c["raw_len"], here + ".raw_len", 0, U32)
        data = files.read(c["path"], here + ".path")
        _check_frame(data, raw_len, here)
        out.append({"data": data, "raw_len": raw_len})
    return out


def _check_frame(data, raw_len, where):
    """Every CHUNK-ZSTD-FRAME condition and CDAT-CHUNK-LEN, read from the
    frame and block headers. Nothing is decompressed (A.8)."""
    if len(data) > CHUNK_LEN_CAP:
        raise Rejected(RULE, "%s: comp_len exceeds 256 MiB (CDAT-CHUNK-LEN)" % where)
    if raw_len > CHUNK_LEN_CAP:
        raise Rejected(RULE, "%s: raw_len exceeds 268 435 456 (CHUNK-ZSTD-FRAME)" % where)
    try:
        info = zframe.inspect(data)
    except zframe.BadFrame as e:
        raise Rejected(RULE, "%s: not a zstd frame: %s (CHUNK-ZSTD-FRAME)" % (where, e))
    if info.frame_len != len(data):
        raise Rejected(RULE, "%s: not exactly one zstd frame (CHUNK-ZSTD-FRAME)" % where)
    if info.has_dict_id:
        raise Rejected(RULE, "%s: frame carries a dictionary ID (CHUNK-ZSTD-FRAME)" % where)
    if info.content_size is None:
        raise Rejected(RULE, "%s: frame header has no content size (CHUNK-ZSTD-FRAME)" % where)
    if info.content_size != raw_len:
        raise Rejected(RULE, "%s: raw_len disagrees with the frame (CHUNK-ZSTD-FRAME)" % where)
    if info.window_size > WINDOW_CAP:
        raise Rejected(RULE, "%s: window exceeds 8 MiB (CHUNK-ZSTD-FRAME)" % where)


def _transcript(value, n_chapters, files):
    t = _obj(value, "transcript", required=("granularity", "chunks"))
    if not _is_int(t["granularity"]) or t["granularity"] not in (1, 2):
        raise _schema("transcript.granularity must be 1 or 2")
    return {"granularity": t["granularity"],
            "chunks": _chunks(t["chunks"], "transcript.chunks", n_chapters, files)}


def _sync(value, n_chapters, files):
    if not isinstance(value, list):
        raise _schema("sync must be an array")
    if len(value) > MAX_EDITIONS:
        raise Rejected(RULE, "more than 127 editions (SYNC-EDITION-COUNT)")
    out = []
    for i, entry in enumerate(value):
        here = "sync[%d]" % i
        e = _obj(entry, here, required=("edition_id", "locator_scheme", "anchor_granularity",
                                        "content_hash", "chunks"))
        edition_id = _text(e["edition_id"], here + ".edition_id", max_bytes=U16)
        scheme = _int(e["locator_scheme"], here + ".locator_scheme", 0, U8)
        # A.15 SYNC-DESCRIPTOR-WALK: 0x01, or the private range 0x80-0xFF.
        # 0x00 and 0x02-0x7F are reserved.
        if scheme != 0x01 and scheme < 0x80:
            raise Rejected(RULE, "%s.locator_scheme is reserved (SYNC-DESCRIPTOR-WALK)" % here)
        if not _is_int(e["anchor_granularity"]) or e["anchor_granularity"] not in (1, 2):
            raise _schema("%s.anchor_granularity must be 1 or 2" % here)
        out.append({
            "edition_id": edition_id,
            "locator_scheme": scheme,
            "anchor_granularity": e["anchor_granularity"],
            "content_hash": _hex(e["content_hash"], here + ".content_hash", digits=64),
            "chunks": _chunks(e["chunks"], here + ".chunks", n_chapters, files),
        })
    return out


def _protection(value, n_chapters, has_transcript, has_sync):
    # `protect` is required and may be null, and null means absent. So an
    # absent `protect` is read as null.
    p = _obj(value, "protection", required=("key_granularity", "elect_chunk_encryption"),
             optional=("protect",))
    if p["key_granularity"] not in ("title", "chapter"):
        raise _schema("protection.key_granularity must be \"title\" or \"chapter\"")
    per_chapter = p["key_granularity"] == "chapter"
    # key_count is a u16 (A.6), so per-chapter keys cap the chapter count.
    if per_chapter and n_chapters > U16:
        raise Rejected(UNREPRESENTABLE, "more than 65 535 chapters under per-chapter keys")
    key_count = n_chapters if per_chapter else 1

    e = _obj(p["elect_chunk_encryption"], "protection.elect_chunk_encryption",
             required=("trsc", "sync"))
    for key, present in (("trsc", has_transcript), ("sync", has_sync)):
        if not isinstance(e[key], bool):
            raise _schema("elect_chunk_encryption.%s must be a boolean" % key)
        if e[key] and not present:
            raise _schema("elect_chunk_encryption.%s is true for a section the file "
                          "does not have" % key)

    protect = None
    if "protect" in p:
        q = _obj(p["protect"], "protection.protect", required=("scheme", "nonce", "keys"),
                 optional=("subsample_enc_len",))
        if q["scheme"] not in ("full", "subsample"):
            raise _schema("protect.scheme must be \"full\" or \"subsample\"")
        subsample = 0
        if q["scheme"] == "subsample":
            if "subsample_enc_len" not in q:
                raise _schema("protect.subsample_enc_len is required for \"subsample\"")
            subsample = _int(q["subsample_enc_len"], "protect.subsample_enc_len", 16, U16)
        elif "subsample_enc_len" in q:
            raise _schema("protect.subsample_enc_len is forbidden for \"full\"")
        if not isinstance(q["keys"], list) or len(q["keys"]) != key_count:
            raise _schema("protect.keys must have %d entries" % key_count)
        keys = []
        for i, entry in enumerate(q["keys"]):
            k = _obj(entry, "protect.keys[%d]" % i, required=("key_id", "key"))
            keys.append((_hex(k["key_id"], "protect.keys[%d].key_id" % i, digits=32),
                         _hex(k["key"], "protect.keys[%d].key" % i, digits=32)))
        protect = {"scheme": 1 if q["scheme"] == "full" else 2,
                   "subsample_enc_len": subsample,
                   "nonce": _hex(q["nonce"], "protect.nonce", digits=16),
                   "keys": keys}
    return {"per_chapter": per_chapter, "key_count": key_count,
            "elect_trsc": e["trsc"], "elect_sync": e["sync"], "protect": protect}


def _footer(value, files):
    f = _obj(value, "footer", required=(), optional=("total_samples", "waveform", "pause_map"))
    out = {"total_samples": None, "waveform": None, "pause_map": None}
    if "total_samples" in f:
        out["total_samples"] = _int(f["total_samples"], "footer.total_samples", 0, U64)
    if "waveform" in f:
        w = _obj(f["waveform"], "footer.waveform", required=("interval", "peaks"))
        out["waveform"] = {"interval": _int(w["interval"], "footer.waveform.interval", 0, U16),
                           "peaks": files.read(w["peaks"], "footer.waveform.peaks")}
    if "pause_map" in f:
        p = _obj(f["pause_map"], "footer.pause_map", required=("min_pause_ms", "entries"))
        if not isinstance(p["entries"], list):
            raise _schema("footer.pause_map.entries must be an array")
        entries = []
        for i, entry in enumerate(p["entries"]):
            if not isinstance(entry, list) or len(entry) != 2:
                raise _schema("footer.pause_map.entries[%d] must be [start_ms, dur_ms]" % i)
            entries.append((_int(entry[0], "pause_map start_ms", 0, U32),
                            _int(entry[1], "pause_map dur_ms", 0, U32)))
        out["pause_map"] = {
            "min_pause_ms": _int(p["min_pause_ms"], "footer.pause_map.min_pause_ms", 0, U16),
            "entries": entries,
        }
    return out
