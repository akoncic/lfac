/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>
#include <string.h>

#include "align.h"
#include "le.h"
#include "reader_internal.h"

lfac_section_kind lfac_section_kind_of(const uint8_t tag[4])
{
    static const char names[LFAC_SECT_UNKNOWN][5] = {"META", "PROT", "CHAP", "TRSC", "SYNC",
                                                     "SEEK", "AUDI", "CDAT", "FOOT"};
    int k;
    for (k = 0; k < LFAC_SECT_UNKNOWN; k++) {
        if (memcmp(tag, names[k], 4) == 0) {
            return (lfac_section_kind)k;
        }
    }
    return LFAC_SECT_UNKNOWN;
}

static int is_required(lfac_section_kind k)
{
    return k == LFAC_SECT_META || k == LFAC_SECT_PROT || k == LFAC_SECT_CHAP ||
           k == LFAC_SECT_SEEK || k == LFAC_SECT_AUDI || k == LFAC_SECT_FOOT;
}

static lfac_status push_section(lfac_reader *r, const lfac_section *s)
{
    if ((r->section_count & (r->section_count + 1)) == 0) {
        /* Count is 2^k - 1: grow to hold 2^(k+1) - 1. */
        size_t cap = 2 * r->section_count + 1;
        lfac_section *grown = realloc(r->sections, cap * sizeof *grown);
        if (grown == NULL) {
            return LFAC_ERR_NOMEM;
        }
        r->sections = grown;
    }
    r->sections[r->section_count++] = *s;
    return LFAC_OK;
}

/*
 * Walk the section framing from first_section_off to FOOT (A.2, A.4).
 * Only the 16-byte framings are read. Bodies are skipped by length, known
 * or not, so the walk costs one small read per section.
 *
 * The walk is authoritative. Where the header's flags disagree with the
 * sections found, the sections found are the sections present (A.2).
 */
lfac_status lfac_section_walk(lfac_reader *r)
{
    const lfac_header *h = &r->header;
    uint64_t off = h->first_section_off;
    int seen[LFAC_SECT_UNKNOWN] = {0};
    int last_known = -1;
    int have_trsc, have_sync, have_cdat;
    int k;

    for (;;) {
        uint8_t f[LFAC_FRAMING_LEN];
        lfac_section s;
        uint64_t body_end, next;
        lfac_status st;

        if (r->section_count >= LFAC_MAX_SECTIONS) {
            return LFAC_ERR_FRAMING;
        }
        /* Every section begins on an 8-byte boundary (A.1). */
        if (!lfac_is_aligned8(off)) {
            return LFAC_ERR_FRAMING;
        }
        st = lfac_source_read(&r->src, off, f, sizeof f);
        if (st != LFAC_OK) {
            return st == LFAC_ERR_TRUNCATED ? LFAC_ERR_FRAMING : st;
        }

        memcpy(s.tag, f, 4);
        s.kind = lfac_section_kind_of(s.tag);
        s.sflags = lfac_load_le32(f + 4);
        s.body_len = lfac_load_le64(f + 8);
        s.offset = off;
        s.body_off = off + LFAC_FRAMING_LEN; /* cannot wrap: the read above succeeded */
        s.unreadable = (s.sflags & LFAC_SFLAG_COMPRESSED) != 0;

        /* body_len comes from the file. Check it against what is left
         * before adding, so a huge value cannot wrap the offset. */
        if (s.body_len > r->src.size - s.body_off) {
            return LFAC_ERR_FRAMING;
        }
        body_end = s.body_off + s.body_len;

        if (s.kind != LFAC_SECT_UNKNOWN) {
            /* Known sections appear at most once and in A.2's order. */
            if (seen[s.kind] || (int)s.kind < last_known) {
                return LFAC_ERR_SECTION_ORDER;
            }
            seen[s.kind] = 1;
            last_known = (int)s.kind;
        }
        /* META is first. An unrecognized section may sit anywhere after
         * META and before FOOT, not ahead of META (A.2). */
        if (r->section_count == 0 && s.kind != LFAC_SECT_META) {
            return LFAC_ERR_SECTION_ORDER;
        }
        /* 1.0 defines no whole-section compression. A reader that meets
         * bit 0 cannot read that section: it skips an optional one and
         * rejects the file for any other (A.4). */
        if (s.unreadable && is_required(s.kind)) {
            return LFAC_ERR_UNSUPPORTED;
        }

        if (s.kind == LFAC_SECT_FOOT) {
            /* FOOT is the last bytes of the file, with no padding after
             * it: the end record's trailer has to sit at EOF-24 (A.13). */
            if (body_end != r->src.size) {
                return LFAC_ERR_FRAMING;
            }
            s.framed_len = LFAC_FRAMING_LEN + s.body_len;
            st = push_section(r, &s);
            if (st != LFAC_OK) {
                return st;
            }
            break;
        }

        if (lfac_align8(body_end, &next) != LFAC_OK || next > r->src.size) {
            return LFAC_ERR_FRAMING;
        }
        s.framed_len = next - off;
        st = push_section(r, &s);
        if (st != LFAC_OK) {
            return st;
        }
        if (next == r->src.size) {
            /* The file ended on a section boundary with no FOOT. */
            return LFAC_ERR_SECTION_ORDER;
        }
        off = next;
    }

    for (k = 0; k < LFAC_SECT_UNKNOWN; k++) {
        if (is_required((lfac_section_kind)k) && !seen[k]) {
            return LFAC_ERR_SECTION_ORDER;
        }
    }

    /* The header's three offsets must point at the framing the walk found
     * (A.3, HDR-OFFSETS, a hard rule). The reader rejects here and does
     * not carry on from the walk: a streaming client uses these offsets
     * so that it need not walk, so they cannot be advisory. */
    if (lfac_reader_find(r, LFAC_SECT_SEEK)->offset != h->seek_index_off ||
        lfac_reader_find(r, LFAC_SECT_AUDI)->offset != h->payload_off ||
        lfac_reader_find(r, LFAC_SECT_FOOT)->offset != h->footer_off) {
        return LFAC_ERR_HEADER_FIELD;
    }

    /* From here on the file is usable. What follows is reported and
     * survived (A.15: soft for a reader). */
    have_trsc = seen[LFAC_SECT_TRSC];
    have_sync = seen[LFAC_SECT_SYNC];
    have_cdat = seen[LFAC_SECT_CDAT];
    if (((h->flags & LFAC_FLAG_TRSC) != 0) != have_trsc ||
        ((h->flags & LFAC_FLAG_SYNC) != 0) != have_sync ||
        have_cdat != (have_trsc || have_sync)) {
        r->defects |= LFAC_DEFECT_FLAGS_SECTIONS;
    }
    if (h->payload_off > LFAC_CORE_BOUND) {
        r->defects |= LFAC_DEFECT_CORE_BOUND;
    }
    return LFAC_OK;
}
