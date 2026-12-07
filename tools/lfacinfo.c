/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacinfo: print the structure of an LFAC file.
 *
 * It prints the fixed header and the section table, and when asked the
 * footer's records, the chapter table, the seek point for a time, and the
 * transcript and sync data.
 *
 * Exit status: 0 the file opened, 2 the reader rejected it, 3 usage or I/O
 * error. A rejection is a normal result for this tool, so it has its own
 * status and is never reported as a crash.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "filerw.h"
#include "filesrc.h"
#include "lfac/lfac_protect.h"
#include "lfac/lfac_read.h"
#include "lfac/lfac_text.h"

#define EXIT_REJECTED 2
#define EXIT_USAGE 3

static void usage(void)
{
    fputs("usage: lfacinfo [--json] [--footer] [--chapters] [--seek <ms>]... [--text]\n"
          "                [--text-at <edition> <ms>]... [--from-end] [--trace-reads] <file>\n"
          "  --json         machine-readable output\n"
          "  --footer       also read and list the footer's records\n"
          "  --chapters     also read and list the chapter table\n"
          "  --seek <ms>    also look up the seek point for a time; may be repeated\n"
          "  --keys <file>  keys for encrypted transcript and sync chunks\n"
          "  --text         also read the transcript and every sync edition\n"
          "  --text-at <edition> <ms>  translate a time to a text position; may be repeated\n"
          "  --from-end     locate the footer from the LFACEND. trailer only\n"
          "  --trace-reads  log every byte range read to stderr\n",
          stderr);
}

/* A tag is four ASCII characters in a conforming file, but this tool is
 * pointed at damaged files too. Anything unprintable is shown as '?'. */
static void tag_text(const uint8_t tag[4], char out[5])
{
    int i;
    for (i = 0; i < 4; i++) {
        out[i] = (tag[i] >= 0x20 && tag[i] < 0x7F && tag[i] != '"' && tag[i] != '\\')
                     ? (char)tag[i] : '?';
    }
    out[4] = '\0';
}

static void print_defects_text(unsigned d)
{
    if (d & LFAC_DEFECT_FLAGS_SECTIONS) {
        puts("defect: header flags disagree with the sections present (the sections win)");
    }
    if (d & LFAC_DEFECT_CORE_BOUND) {
        puts("defect: navigation core exceeds 2 MiB");
    }
    if (d & LFAC_DEFECT_FOOTER_TABLE) {
        puts("defect: FOOT record 0x01 or 0x02 is missing or disagrees with the section walk");
    }
}

static void print_text(const lfac_reader *r, int want_footer, lfac_status foot_st)
{
    const lfac_header *h = lfac_reader_header(r);
    size_t i;

    printf("LFAC %u.%u\n", h->version_major, h->version_minor);
    printf("flags             0x%04x%s%s%s\n", h->flags,
           (h->flags & LFAC_FLAG_ENCRYPTED) ? " encrypted" : "",
           (h->flags & LFAC_FLAG_TRSC) ? " transcript" : "",
           (h->flags & LFAC_FLAG_SYNC) ? " sync" : "");
    printf("codec_id          0x%02x\n", h->codec_id);
    printf("channels          %u\n", h->channels);
    printf("pre_skip          %u\n", h->pre_skip);
    printf("duration_ms       %llu\n", (unsigned long long)h->duration_ms);
    printf("seek_index_off    %llu\n", (unsigned long long)h->seek_index_off);
    printf("payload_off       %llu\n", (unsigned long long)h->payload_off);
    printf("footer_off        %llu\n", (unsigned long long)h->footer_off);
    printf("first_section_off %llu\n", (unsigned long long)h->first_section_off);
    printf("enc_nonce         ");
    for (i = 0; i < 8; i++) {
        printf("%02x", h->enc_nonce[i]);
    }
    printf("\ncrc32             0x%08x\n\n", h->crc32);

    printf("%-5s %12s %12s %12s  %s\n", "tag", "offset", "body_len", "framed_len", "sflags");
    for (i = 0; i < lfac_reader_section_count(r); i++) {
        const lfac_section *s = lfac_reader_section(r, i);
        char tag[5];
        tag_text(s->tag, tag);
        printf("%-5s %12llu %12llu %12llu  0x%08x%s%s\n", tag,
               (unsigned long long)s->offset, (unsigned long long)s->body_len,
               (unsigned long long)s->framed_len, s->sflags,
               s->kind == LFAC_SECT_UNKNOWN ? " (unrecognized, skipped)" : "",
               s->unreadable ? " (compressed, unreadable in 1.0)" : "");
    }

    if (want_footer) {
        putchar('\n');
        if (foot_st != LFAC_OK) {
            printf("footer: %s, not used\n", lfac_status_str(foot_st));
        } else {
            uint64_t ts;
            for (i = 0; i < lfac_reader_footer_record_count(r); i++) {
                const lfac_footer_record *rec = lfac_reader_footer_record(r, i);
                printf("record 0x%02x %12llu bytes at %llu\n", rec->rtag,
                       (unsigned long long)rec->rlen, (unsigned long long)rec->body_off);
            }
            if (lfac_reader_total_samples(r, &ts)) {
                printf("total_samples     %llu\n", (unsigned long long)ts);
            }
        }
    }
    print_defects_text(lfac_reader_defects(r));
}

static void print_json(const lfac_reader *r, int want_footer, lfac_status foot_st)
{
    const lfac_header *h = lfac_reader_header(r);
    unsigned d = lfac_reader_defects(r);
    size_t i;

    printf("{\"status\":\"ok\",\"header\":{");
    printf("\"version_major\":%u,\"version_minor\":%u,\"flags\":%u,", h->version_major,
           h->version_minor, h->flags);
    printf("\"codec_id\":%u,\"channels\":%u,\"pre_skip\":%u,", h->codec_id, h->channels,
           h->pre_skip);
    printf("\"duration_ms\":%llu,\"seek_index_off\":%llu,\"payload_off\":%llu,",
           (unsigned long long)h->duration_ms, (unsigned long long)h->seek_index_off,
           (unsigned long long)h->payload_off);
    printf("\"footer_off\":%llu,\"first_section_off\":%llu,\"enc_nonce\":\"",
           (unsigned long long)h->footer_off, (unsigned long long)h->first_section_off);
    for (i = 0; i < 8; i++) {
        printf("%02x", h->enc_nonce[i]);
    }
    printf("\",\"crc32\":%u},\"sections\":[", h->crc32);
    for (i = 0; i < lfac_reader_section_count(r); i++) {
        const lfac_section *s = lfac_reader_section(r, i);
        char tag[5];
        tag_text(s->tag, tag);
        printf("%s{\"tag\":\"%s\",\"known\":%s,\"offset\":%llu,\"body_off\":%llu,"
               "\"body_len\":%llu,\"framed_len\":%llu,\"sflags\":%u,\"unreadable\":%s}",
               i ? "," : "", tag, s->kind == LFAC_SECT_UNKNOWN ? "false" : "true",
               (unsigned long long)s->offset, (unsigned long long)s->body_off,
               (unsigned long long)s->body_len, (unsigned long long)s->framed_len, s->sflags,
               s->unreadable ? "true" : "false");
    }
    printf("]");
    if (want_footer) {
        uint64_t ts;
        printf(",\"footer\":{\"status\":\"%s\",\"records\":[",
               foot_st == LFAC_OK ? "ok" : "void");
        for (i = 0; i < lfac_reader_footer_record_count(r); i++) {
            const lfac_footer_record *rec = lfac_reader_footer_record(r, i);
            printf("%s{\"rtag\":%u,\"rlen\":%llu,\"body_off\":%llu}", i ? "," : "", rec->rtag,
                   (unsigned long long)rec->rlen, (unsigned long long)rec->body_off);
        }
        printf("]");
        if (lfac_reader_total_samples(r, &ts)) {
            printf(",\"total_samples\":%llu", (unsigned long long)ts);
        }
        printf("}");
    }
    /* Read after the footer, which can add a defect of its own. */
    d = lfac_reader_defects(r);
    {
        static const struct {
            unsigned bit;
            const char *name;
        } names[] = {{LFAC_DEFECT_FLAGS_SECTIONS, "flags-sections"},
                     {LFAC_DEFECT_CORE_BOUND, "core-bound"},
                     {LFAC_DEFECT_FOOTER_TABLE, "footer-table"}};
        int first = 1;
        printf(",\"defects\":[");
        for (i = 0; i < sizeof names / sizeof names[0]; i++) {
            if (d & names[i].bit) {
                printf("%s\"%s\"", first ? "" : ",", names[i].name);
                first = 0;
            }
        }
        printf("]");
    }
}

/* JSON text for a title, which is arbitrary bytes from the file. Anything
 * that is not printable ASCII goes out as a \u00XX escape of the byte, so
 * the output is always valid JSON and the bytes can be recovered. */
static void json_bytes(const uint8_t *p, size_t n)
{
    size_t i;
    putchar('"');
    for (i = 0; i < n; i++) {
        if (p[i] >= 0x20 && p[i] < 0x7F && p[i] != '"' && p[i] != '\\') {
            putchar(p[i]);
        } else {
            printf("\\u%04x", p[i]);
        }
    }
    putchar('"');
}

#define MAX_SEEKS 64

/* The parts that are read only when asked for. In JSON they are members of
 * the top-level object, so they are printed before it is closed. */
static void print_extras(lfac_reader *r, int json, int want_chapters, const uint64_t *seeks,
                         int n_seeks)
{
    size_t i;
    int k;

    if (want_chapters) {
        lfac_status st = lfac_reader_load_chapters(r);
        if (json) {
            printf(",\"chapters\":{\"status\":\"%s\",\"records\":[", st == LFAC_OK ? "ok" : "bad");
        } else if (st != LFAC_OK) {
            printf("\nchapters: %s\n", lfac_status_str(st));
        } else {
            printf("\n%-4s %14s %10s %5s  %s\n", "#", "start_ms", "seek_entry", "depth", "title");
        }
        for (i = 0; st == LFAC_OK && i < lfac_reader_chapter_count(r); i++) {
            const lfac_chapter_rec *c = lfac_reader_chapter(r, i);
            if (json) {
                printf("%s{\"start_ms\":%llu,\"seek_entry\":%u,\"depth\":%u,\"title\":",
                       i ? "," : "", (unsigned long long)c->start_ms, c->seek_entry, c->depth);
                json_bytes(c->title, c->title_len);
                printf("}");
            } else {
                printf("%-4zu %14llu %10u %5u  %.*s\n", i, (unsigned long long)c->start_ms,
                       c->seek_entry, c->depth, (int)(c->title_len > 200 ? 200 : c->title_len),
                       (const char *)c->title);
            }
        }
        if (json) {
            printf("]}");
        }
    }
    if (n_seeks > 0 && json) {
        printf(",\"seeks\":[");
    }
    for (k = 0; k < n_seeks; k++) {
        lfac_seek_point sp;
        lfac_status st = lfac_reader_seek(r, seeks[k], &sp);
        if (json) {
            printf("%s{\"t_ms\":%llu,\"status\":\"%s\"", k ? "," : "",
                   (unsigned long long)seeks[k], st == LFAC_OK ? "ok" : lfac_status_str(st));
            if (st == LFAC_OK) {
                /* discard_samples is per channel, with no pre_skip term
                 * (A.10). */
                printf(",\"entry\":%u,\"record_off\":%llu,\"decode_start_ms\":%llu,"
                       "\"sequence\":%llu,\"pre_roll\":%u,\"discard_samples\":%llu",
                       sp.entry, (unsigned long long)sp.record_off,
                       (unsigned long long)sp.decode_start_ms, (unsigned long long)sp.sequence,
                       sp.pre_roll, (unsigned long long)((seeks[k] - sp.decode_start_ms) * 48));
            }
            printf("}");
        } else if (st != LFAC_OK) {
            printf("\nseek %llu ms: %s\n", (unsigned long long)seeks[k], lfac_status_str(st));
        } else {
            printf("\nseek %llu ms: entry %u, read from %llu, decode from %llu ms "
                   "(packet %llu), discard %llu samples\n",
                   (unsigned long long)seeks[k], sp.entry, (unsigned long long)sp.record_off,
                   (unsigned long long)sp.decode_start_ms, (unsigned long long)sp.sequence,
                   (unsigned long long)((seeks[k] - sp.decode_start_ms) * 48));
        }
    }
    if (n_seeks > 0 && json) {
        printf("]");
    }
}

/*
 * --text: the transcript and every sync edition, chapter by chapter, as
 * the reader hands them out. A chunk that fails is reported and the rest
 * carry on, which is what "soft" means for a reader (A.15).
 */
static void print_text_data(lfac_reader *r, int json)
{
    const lfac_status st = lfac_reader_load_text(r);
    const size_t n_chapters = st == LFAC_OK ? lfac_reader_chapter_count(r) : 0;
    uint8_t granularity = 0;
    size_t k, e, i;
    uint32_t w;
    int has;

    if (st != LFAC_OK) {
        if (json) {
            printf(",\"text\":{\"status\":\"%s\"}", lfac_status_str(st));
        } else {
            printf("\ntext: %s\n", lfac_status_str(st));
        }
        return;
    }
    has = lfac_reader_transcript(r, &granularity);
    if (json) {
        const unsigned d = lfac_reader_defects(r);
        printf(",\"text\":{\"status\":\"ok\",\"trsc_skipped\":%s,\"sync_skipped\":%s,"
               "\"transcript\":",
               (d & LFAC_DEFECT_TRSC) ? "true" : "false", (d & LFAC_DEFECT_SYNC) ? "true" : "false");
        if (!has) {
            printf("null");
        } else {
            printf("{\"granularity\":%u,\"chapters\":[", granularity);
        }
    } else {
        printf("\ntranscript: %s\n", has ? (granularity == 2 ? "word level" : "sentence level")
                                         : "none");
    }
    for (k = 0; has && k < n_chapters; k++) {
        lfac_transcript t;
        int present = 0;
        const lfac_status cs = lfac_reader_transcript_chapter(r, k, &present, &t);
        if (!json) {
            printf("  chapter %zu: %s, %zu spans\n", k,
                   cs != LFAC_OK ? lfac_status_str(cs) : present ? "ok" : "no chunk", t.count);
            lfac_transcript_free(&t);
            continue;
        }
        printf("%s{\"status\":\"%s\",\"present\":%s,\"spans\":[", k ? "," : "",
               cs == LFAC_OK ? "ok" : lfac_status_str(cs), present ? "true" : "false");
        for (i = 0; i < t.count; i++) {
            const lfac_text_span *sp = &t.spans[i];
            printf("%s{\"start_delta_ms\":%u,\"start_ms\":%llu,\"dur_ms\":%u,\"text\":",
                   i ? "," : "", sp->start_delta_ms, (unsigned long long)sp->start_ms, sp->dur_ms);
            json_bytes(sp->text, sp->text_len);
            printf(",\"words\":[");
            for (w = 0; w < sp->word_count; w++) {
                printf("%s[%u,%u,%u]", w ? "," : "", sp->words[w].start_delta_ms,
                       sp->words[w].off, sp->words[w].len);
            }
            printf("]}");
        }
        printf("]}");
        lfac_transcript_free(&t);
    }
    if (json) {
        printf("%s,\"editions\":[", has ? "]}" : "");
    }
    for (e = 0; e < lfac_reader_edition_count(r); e++) {
        lfac_edition ed;
        (void)lfac_reader_edition(r, e, &ed);
        if (json) {
            printf("%s{\"locator_scheme\":%u,\"anchor_granularity\":%u,\"known_scheme\":%s,"
                   "\"edition_id\":",
                   e ? "," : "", ed.locator_scheme, ed.anchor_granularity,
                   ed.known_scheme ? "true" : "false");
            json_bytes(ed.edition_id, ed.edition_id_len);
            printf(",\"content_hash\":\"");
            for (i = 0; i < 32; i++) {
                printf("%02x", ed.content_hash[i]);
            }
            printf("\",\"chapters\":[");
        } else {
            printf("edition %zu: %.*s, scheme 0x%02x%s\n", e,
                   (int)(ed.edition_id_len > 100 ? 100 : ed.edition_id_len),
                   (const char *)ed.edition_id, ed.locator_scheme,
                   ed.known_scheme ? "" : " (not known to this reader, skipped)");
        }
        for (k = 0; k < n_chapters; k++) {
            lfac_anchor_list a;
            int present = 0;
            const lfac_status cs = lfac_reader_anchors(r, e, k, &present, &a);
            if (!json) {
                printf("  chapter %zu: %s, %zu anchors\n", k,
                       cs != LFAC_OK ? lfac_status_str(cs) : present ? "ok" : "no chunk", a.count);
                lfac_anchor_list_free(&a);
                continue;
            }
            printf("%s{\"status\":\"%s\",\"present\":%s,\"anchors\":[", k ? "," : "",
                   cs == LFAC_OK ? "ok" : lfac_status_str(cs), present ? "true" : "false");
            for (i = 0; i < a.count; i++) {
                printf("%s{\"audio_delta_ms\":%u,\"audio_ms\":%llu,\"aflags\":%u,\"locator\":",
                       i ? "," : "", a.anchors[i].audio_delta_ms,
                       (unsigned long long)a.anchors[i].audio_ms, a.anchors[i].aflags);
                json_bytes(a.anchors[i].locator, a.anchors[i].locator_len);
                printf("}");
            }
            printf("]}");
            lfac_anchor_list_free(&a);
        }
        if (json) {
            printf("]}");
        }
    }
    if (json) {
        printf("]}");
    }
}

typedef struct text_at {
    size_t edition;
    uint64_t t_ms;
} text_at;

/*
 * --text-at <edition> <ms>: audio to text (A.9). The chapter is the last
 * one that starts at or before the time, and only that chapter's chunk is
 * read.
 */
static void print_text_at(lfac_reader *r, int json, const text_at *q, int n)
{
    lfac_status st = lfac_reader_load_text(r);
    int i;

    if (json) {
        printf(",\"text_at\":[");
    }
    for (i = 0; i < n; i++) {
        const lfac_anchor *hit = NULL;
        lfac_anchor_list a;
        size_t k = 0, c;
        int present = 0;
        lfac_status qs = st;

        memset(&a, 0, sizeof a);
        if (qs == LFAC_OK && q[i].t_ms >= lfac_reader_header(r)->duration_ms) {
            qs = LFAC_ERR_RANGE;
        }
        if (qs == LFAC_OK) {
            for (c = 0; c < lfac_reader_chapter_count(r); c++) {
                if (lfac_reader_chapter(r, c)->start_ms <= q[i].t_ms) {
                    k = c;
                }
            }
            qs = lfac_reader_anchors(r, q[i].edition, k, &present, &a);
        }
        if (qs == LFAC_OK && present) {
            hit = lfac_anchors_audio_to_text(&a, q[i].t_ms - lfac_reader_chapter(r, k)->start_ms);
        }
        if (json) {
            printf("%s{\"edition\":%zu,\"t_ms\":%llu,\"status\":\"%s\",\"chapter\":%zu,"
                   "\"position\":",
                   i ? "," : "", q[i].edition, (unsigned long long)q[i].t_ms,
                   qs == LFAC_OK ? "ok" : lfac_status_str(qs), k);
            if (hit == NULL) {
                printf("null}");
            } else {
                printf("{\"anchor\":%zu,\"audio_ms\":%llu,\"locator\":", (size_t)(hit - a.anchors),
                       (unsigned long long)hit->audio_ms);
                json_bytes(hit->locator, hit->locator_len);
                printf("}}");
            }
        } else if (qs != LFAC_OK) {
            printf("\ntext at %llu ms, edition %zu: %s\n", (unsigned long long)q[i].t_ms,
                   q[i].edition, lfac_status_str(qs));
        } else if (hit == NULL) {
            printf("\ntext at %llu ms, edition %zu: no position in chapter %zu\n",
                   (unsigned long long)q[i].t_ms, q[i].edition, k);
        } else {
            printf("\ntext at %llu ms, edition %zu: chapter %zu, anchor %zu, %.*s\n",
                   (unsigned long long)q[i].t_ms, q[i].edition, k, (size_t)(hit - a.anchors),
                   (int)(hit->locator_len > 200 ? 200 : hit->locator_len),
                   (const char *)hit->locator);
        }
        lfac_anchor_list_free(&a);
    }
    if (json) {
        printf("]");
    }
}

int main(int argc, char **argv)
{
    int want_text = 0, n_at = 0;
    const char *keys_path = NULL;
    text_at at[MAX_SEEKS];
    int json = 0, want_footer = 0, from_end = 0, trace = 0, want_chapters = 0, n_seeks = 0;
    uint64_t seeks[MAX_SEEKS];
    const char *path = NULL;
    lfac_filesrc fs;
    lfac_reader *r = NULL;
    lfac_status st, foot_st = LFAC_OK;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--footer") == 0) {
            want_footer = 1;
        } else if (strcmp(argv[i], "--from-end") == 0) {
            from_end = 1;
        } else if (strcmp(argv[i], "--trace-reads") == 0) {
            trace = 1;
        } else if (strcmp(argv[i], "--chapters") == 0) {
            want_chapters = 1;
        } else if (strcmp(argv[i], "--seek") == 0 && i + 1 < argc && n_seeks < MAX_SEEKS) {
            char *end;
            seeks[n_seeks++] = strtoull(argv[++i], &end, 10);
            if (*end != '\0') {
                usage();
                return EXIT_USAGE;
            }
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            keys_path = argv[++i];
        } else if (strcmp(argv[i], "--text") == 0) {
            want_text = 1;
        } else if (strcmp(argv[i], "--text-at") == 0 && i + 2 < argc && n_at < MAX_SEEKS) {
            char *end, *end2;
            at[n_at].edition = (size_t)strtoull(argv[++i], &end, 10);
            at[n_at++].t_ms = strtoull(argv[++i], &end2, 10);
            if (*end != '\0' || *end2 != '\0') {
                usage();
                return EXIT_USAGE;
            }
        } else if (argv[i][0] == '-' || path != NULL) {
            usage();
            return EXIT_USAGE;
        } else {
            path = argv[i];
        }
    }
    if (path == NULL) {
        usage();
        return EXIT_USAGE;
    }
    if (lfac_filesrc_open(&fs, path) != 0) {
        fprintf(stderr, "lfacinfo: cannot open %s\n", path);
        return EXIT_USAGE;
    }
    if (trace) {
        fs.trace = stderr;
    }

    if (from_end) {
        /* The recovery path: no header, only the trailer at EOF-24. */
        uint64_t off = 0;
        st = lfac_footer_locate_from_end(&fs.src, &off);
        if (st != LFAC_OK) {
            if (json) {
                printf("{\"status\":\"rejected\",\"reason\":\"%s\"}\n", lfac_status_str(st));
            } else {
                printf("no footer found from the end of the file: %s\n", lfac_status_str(st));
            }
            lfac_filesrc_close(&fs);
            return EXIT_REJECTED;
        }
        if (json) {
            printf("{\"status\":\"ok\",\"footer_off\":%llu}\n", (unsigned long long)off);
        } else {
            printf("footer_off %llu\n", (unsigned long long)off);
        }
        lfac_filesrc_close(&fs);
        return 0;
    }

    st = lfac_reader_open(&fs.src, &r);
    if (st != LFAC_OK) {
        if (json) {
            printf("{\"status\":\"rejected\",\"reason\":\"%s\"}\n", lfac_status_str(st));
        } else {
            printf("rejected: %s\n", lfac_status_str(st));
        }
        lfac_filesrc_close(&fs);
        return EXIT_REJECTED;
    }
    if (want_footer) {
        foot_st = lfac_reader_load_footer(r);
    }
    if (keys_path != NULL) {
        /* For encrypted transcript and sync chunks. A key is used only
         * for the slots that name its ID. */
        lfac_key *keys = NULL;
        size_t n_keys = 0, k;
        if (lfac_keyfile_read(keys_path, &keys, &n_keys) != 0) {
            fprintf(stderr, "lfacinfo: cannot read keys from %s\n", keys_path);
            lfac_reader_close(r);
            lfac_filesrc_close(&fs);
            return EXIT_USAGE;
        }
        if (lfac_reader_load_protection(r) == LFAC_OK) {
            for (k = 0; k < n_keys; k++) {
                lfac_reader_add_key(r, &keys[k]);
            }
        }
        free(keys);
    }
    if (json) {
        print_json(r, want_footer, foot_st);
        print_extras(r, 1, want_chapters, seeks, n_seeks);
        if (want_text) {
            print_text_data(r, 1);
        }
        if (n_at > 0) {
            print_text_at(r, 1, at, n_at);
        }
        printf("}\n");
    } else {
        print_text(r, want_footer, foot_st);
        print_extras(r, 0, want_chapters, seeks, n_seeks);
        if (want_text) {
            print_text_data(r, 0);
        }
        if (n_at > 0) {
            print_text_at(r, 0, at, n_at);
        }
    }
    lfac_reader_close(r);
    lfac_filesrc_close(&fs);
    return 0;
}
