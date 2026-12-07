/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
#include <stdlib.h>

#include "le.h"
#include "reader_internal.h"

#define AUDI_WINDOW 65536u

/*
 * Walk the AUDI records (A.10): at offset o require o + 2 <= body_len,
 * read plen, require plen >= 1 and o + 2 + plen <= body_len, advance. The
 * walk must end with o exactly equal to body_len.
 *
 * Only the 2-byte length prefixes are needed, so the body is read through
 * a sliding window and payload bytes are skipped without being examined.
 * The prefixes are cleartext in a protected file (A.6), so this needs no
 * key.
 */
lfac_status lfac_audi_walk(const lfac_source *src, const lfac_section *audi,
                           uint64_t *record_count)
{
    uint8_t *win;
    uint64_t win_off = 0; /* body offset of win[0] */
    size_t win_len = 0;
    uint64_t o = 0, n = 0;
    const uint64_t len = audi->body_len;
    lfac_status st = LFAC_OK;

    win = malloc(AUDI_WINDOW);
    if (win == NULL) {
        return LFAC_ERR_NOMEM;
    }

    while (o < len) {
        uint16_t plen;

        if (len - o < 2) {
            st = LFAC_ERR_AUDI_TILE; /* a one-byte residue */
            break;
        }
        if (o < win_off || o + 2 > win_off + win_len) {
            /* Slide the window to start at this prefix. */
            uint64_t want = len - o;
            win_len = want < AUDI_WINDOW ? (size_t)want : AUDI_WINDOW;
            win_off = o;
            st = lfac_source_read(src, audi->body_off + o, win, win_len);
            if (st != LFAC_OK) {
                break;
            }
        }
        plen = lfac_load_le16(win + (size_t)(o - win_off));
        if (plen == 0) {
            st = LFAC_ERR_AUDI_PLEN_ZERO;
            break;
        }
        if ((uint64_t)plen > len - o - 2) {
            st = LFAC_ERR_AUDI_TILE; /* the final record overruns the body */
            break;
        }
        o += 2u + plen;
        n++;
    }

    free(win);
    if (st == LFAC_OK) {
        *record_count = n;
    }
    return st;
}

lfac_status lfac_audi_cursor_open(lfac_audi_cursor *c, const lfac_source *src,
                                  uint64_t body_off, uint64_t body_len)
{
    c->src = src;
    c->body_off = body_off;
    c->body_len = body_len;
    c->win_off = 0;
    c->win_len = 0;
    c->index = 0;
    c->off = 0;
    c->win = malloc(AUDI_WINDOW);
    return c->win != NULL ? LFAC_OK : LFAC_ERR_NOMEM;
}

lfac_status lfac_audi_cursor_to(lfac_audi_cursor *c, uint64_t index, uint64_t *off)
{
    while (c->index < index) {
        uint16_t plen;

        if (c->body_len - c->off < 2) {
            return LFAC_ERR_AUDI_TILE;
        }
        if (c->off < c->win_off || c->off + 2 > c->win_off + c->win_len) {
            uint64_t want = c->body_len - c->off;
            lfac_status st;
            c->win_len = want < AUDI_WINDOW ? (size_t)want : AUDI_WINDOW;
            c->win_off = c->off;
            st = lfac_source_read(c->src, c->body_off + c->off, c->win, c->win_len);
            if (st != LFAC_OK) {
                return st;
            }
        }
        plen = lfac_load_le16(c->win + (size_t)(c->off - c->win_off));
        if (plen == 0) {
            return LFAC_ERR_AUDI_PLEN_ZERO;
        }
        if ((uint64_t)plen > c->body_len - c->off - 2) {
            return LFAC_ERR_AUDI_TILE;
        }
        c->off += 2u + plen;
        c->index++;
    }
    /* A record must start here: the cursor may not rest on the end of the
     * body. */
    if (c->off >= c->body_len) {
        return LFAC_ERR_AUDI_TILE;
    }
    *off = c->off;
    return LFAC_OK;
}

void lfac_audi_cursor_close(lfac_audi_cursor *c)
{
    free(c->win);
    c->win = NULL;
}

/* Room for one whole record of the largest size, twice over, so a refill
 * always brings in the record the iterator is on. */
#define ITER_WINDOW 131072u

struct lfac_packet_iter {
    const lfac_source *src;
    uint64_t pos, end; /* absolute offsets: the next record, and the end of AUDI's body */
    uint8_t *win;
    uint64_t win_off;
    size_t win_len;
};

lfac_status lfac_packet_iter_open(const lfac_reader *r, uint64_t record_off,
                                  lfac_packet_iter **out)
{
    const lfac_section *audi = lfac_reader_find(r, LFAC_SECT_AUDI);
    lfac_packet_iter *it;

    *out = NULL;
    if (record_off < audi->body_off || record_off > audi->body_off + audi->body_len) {
        return LFAC_ERR_RANGE;
    }
    it = malloc(sizeof *it);
    if (it == NULL) {
        return LFAC_ERR_NOMEM;
    }
    it->win = malloc(ITER_WINDOW);
    if (it->win == NULL) {
        free(it);
        return LFAC_ERR_NOMEM;
    }
    it->src = &r->src;
    it->pos = record_off;
    it->end = audi->body_off + audi->body_len;
    it->win_off = 0;
    it->win_len = 0;
    *out = it;
    return LFAC_OK;
}

/* Make sure [pos, pos + n) is in the window. n is at most 2 + 65535. */
static lfac_status iter_fill(lfac_packet_iter *it, size_t n)
{
    uint64_t want;
    lfac_status st;

    if (it->pos >= it->win_off && it->pos + n <= it->win_off + it->win_len) {
        return LFAC_OK;
    }
    want = it->end - it->pos;
    it->win_len = want < ITER_WINDOW ? (size_t)want : ITER_WINDOW;
    it->win_off = it->pos;
    st = lfac_source_read(it->src, it->pos, it->win, it->win_len);
    if (st != LFAC_OK) {
        it->win_len = 0;
    }
    return st;
}

lfac_status lfac_packet_iter_next(lfac_packet_iter *it, const uint8_t **payload,
                                  uint16_t *plen)
{
    const uint64_t left = it->end - it->pos;
    uint16_t n;
    lfac_status st;

    if (left == 0) {
        return LFAC_END;
    }
    if (left < 2) {
        return LFAC_ERR_AUDI_TILE;
    }
    st = iter_fill(it, 2);
    if (st != LFAC_OK) {
        return st;
    }
    n = lfac_load_le16(it->win + (size_t)(it->pos - it->win_off));
    if (n == 0) {
        return LFAC_ERR_AUDI_PLEN_ZERO;
    }
    if ((uint64_t)n > left - 2) {
        return LFAC_ERR_AUDI_TILE;
    }
    st = iter_fill(it, 2u + n);
    if (st != LFAC_OK) {
        return st;
    }
    *payload = it->win + (size_t)(it->pos - it->win_off) + 2;
    *plen = n;
    it->pos += 2u + n;
    return LFAC_OK;
}

void lfac_packet_iter_close(lfac_packet_iter *it)
{
    if (it != NULL) {
        free(it->win);
        free(it);
    }
}
