/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * bench_oggmux: the container control.
 *
 * Takes the packets of an LFAC encode, unchanged, and writes them as an
 * Ogg Opus file with libogg. Same packets, different container, so the
 * difference in size is the container's alone.
 *
 * usage: bench_oggmux <audio.pkts> <channels> <pre_skip> <out.opus>
 *
 * audio.pkts is an AUDI body: records of a u16 little-endian length and
 * that many bytes (A.10). The Ogg file follows RFC 7845: an OpusHead page,
 * an OpusTags page, then audio pages of at most one second each, which is
 * the page size the RFC recommends for stored files.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ogg/ogg.h>

static int put_pages(ogg_stream_state *os, FILE *out, int flush)
{
    ogg_page og;
    while (flush ? ogg_stream_flush(os, &og) : ogg_stream_pageout(os, &og)) {
        if (fwrite(og.header, 1, (size_t)og.header_len, out) != (size_t)og.header_len ||
            fwrite(og.body, 1, (size_t)og.body_len, out) != (size_t)og.body_len) {
            return 0;
        }
    }
    return 1;
}

int main(int argc, char **argv)
{
    static const char vendor[] = "lfac benchmark";
    unsigned char head[19], tags[8 + 4 + sizeof vendor - 1 + 4];
    ogg_stream_state os;
    ogg_packet op;
    FILE *in, *out;
    unsigned char *body;
    long len, o = 0, n = 0, in_page = 0;
    int channels, pre_skip;

    if (argc != 5) {
        fputs("usage: bench_oggmux <audio.pkts> <channels> <pre_skip> <out.opus>\n", stderr);
        return 3;
    }
    channels = atoi(argv[2]);
    pre_skip = atoi(argv[3]);
    in = fopen(argv[1], "rb");
    out = fopen(argv[4], "wb");
    if (in == NULL || out == NULL || fseek(in, 0, SEEK_END) != 0 || (len = ftell(in)) < 0) {
        return 3;
    }
    rewind(in);
    body = malloc((size_t)len + 1);
    if (body == NULL || fread(body, 1, (size_t)len, in) != (size_t)len) {
        return 3;
    }
    fclose(in);
    ogg_stream_init(&os, 0x4C464143);

    memcpy(head, "OpusHead", 8);
    head[8] = 1;
    head[9] = (unsigned char)channels;
    head[10] = (unsigned char)(pre_skip & 0xFF);
    head[11] = (unsigned char)(pre_skip >> 8);
    head[12] = 0x80; /* 48 000 Hz input rate, little-endian */
    head[13] = 0xBB;
    head[14] = head[15] = 0;
    head[16] = head[17] = 0; /* output gain 0 */
    head[18] = 0;            /* channel mapping family 0 */
    memset(&op, 0, sizeof op);
    op.packet = head;
    op.bytes = sizeof head;
    op.b_o_s = 1;
    ogg_stream_packetin(&os, &op);
    if (!put_pages(&os, out, 1)) {
        return 3;
    }

    memcpy(tags, "OpusTags", 8);
    tags[8] = (unsigned char)(sizeof vendor - 1);
    tags[9] = tags[10] = tags[11] = 0;
    memcpy(tags + 12, vendor, sizeof vendor - 1);
    memset(tags + 12 + sizeof vendor - 1, 0, 4); /* no comments */
    memset(&op, 0, sizeof op);
    op.packet = tags;
    op.bytes = sizeof tags;
    op.packetno = 1;
    ogg_stream_packetin(&os, &op);
    if (!put_pages(&os, out, 1)) {
        return 3;
    }

    while (o + 2 <= len) {
        const long plen = body[o] | (body[o + 1] << 8);
        if (o + 2 + plen > len) {
            break;
        }
        memset(&op, 0, sizeof op);
        op.packet = body + o + 2;
        op.bytes = plen;
        op.packetno = 2 + n;
        op.granulepos = (n + 1) * 960; /* one 20 ms frame per packet */
        o += 2 + plen;
        n++;
        op.e_o_s = o >= len;
        ogg_stream_packetin(&os, &op);
        /* A page per second of audio (RFC 7845, section 3). */
        if (++in_page == 50 || op.e_o_s) {
            if (!put_pages(&os, out, 1)) {
                return 3;
            }
            in_page = 0;
        }
    }
    if (fclose(out) != 0) {
        return 3;
    }
    printf("{\"packets\":%ld,\"packet_bytes\":%ld,\"page_ms\":1000}\n", n, len - 2 * n);
    ogg_stream_clear(&os);
    free(body);
    return 0;
}
