/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacconform: report each A.15 rule as pass, fail or not evaluated, and
 * give the file one of A.15's three verdicts.
 *
 * Exit status: 0 conforming, 1 non-conforming, 4 incomplete, 3 usage or
 * I/O error. A rule with no check would be listed as not implemented. All
 * of A.15's rules have one.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conform.h"
#include "filerw.h"
#include "filesrc.h"

#define EXIT_NONCONFORMING 1
#define EXIT_USAGE 3
#define EXIT_INCOMPLETE 4

static void usage(void)
{
    fputs("usage: lfacconform [--json] [--as-reader] [--keys <file>] <file>\n"
          "  --keys <file>  keys for a protected file, one per line: <key_id hex> <key hex>.\n"
          "               Without them the rules that read ciphertext are not evaluated\n"
          "  --json       machine-readable output\n"
          "  --as-reader  report what a conforming reader does with the file,\n"
          "               instead of judging it as a writer's output\n",
          stderr);
}

static void json_string(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') {
            putchar('\\');
        }
        /* Details are built from fixed text and numbers. Anything else is
         * dropped so the output stays valid JSON. */
        if ((unsigned char)*s >= 0x20 && (unsigned char)*s < 0x7F) {
            putchar(*s);
        }
    }
    putchar('"');
}

static void json_list(const lfac_conform_report *rep, lfac_rule_result which, const char *key,
                      const char *detail_key)
{
    int i, first = 1;
    printf("\"%s\":[", key);
    for (i = 0; i < LFAC_RULE_COUNT; i++) {
        const lfac_rule_report *r = &rep->rules[i];
        if (r->result != which) {
            continue;
        }
        printf("%s", first ? "" : ",");
        first = 0;
        if (detail_key == NULL) {
            json_string(r->name);
        } else {
            printf("{\"rule\":");
            json_string(r->name);
            printf(",\"%s\":", detail_key);
            json_string(r->detail);
            printf("}");
        }
    }
    printf("]");
}

int main(int argc, char **argv)
{
    static lfac_conform_report rep;
    int json = 0, i;
    lfac_role role = LFAC_ROLE_WRITER;
    const char *path = NULL, *keys_path = NULL;
    lfac_key *keys = NULL;
    size_t n_keys = 0;
    lfac_filesrc fs;
    lfac_status st;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--as-reader") == 0) {
            role = LFAC_ROLE_READER;
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            keys_path = argv[++i];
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
    if (keys_path != NULL) {
        const int rc = lfac_keyfile_read(keys_path, &keys, &n_keys);
        if (rc != 0) {
            if (rc < 0) {
                fprintf(stderr, "lfacconform: cannot read %s\n", keys_path);
            } else {
                fprintf(stderr, "lfacconform: %s, line %d: expected <key_id hex> <key hex>\n",
                        keys_path, rc);
            }
            return EXIT_USAGE;
        }
    }
    if (lfac_filesrc_open(&fs, path) != 0) {
        free(keys);
        fprintf(stderr, "lfacconform: cannot open %s\n", path);
        return EXIT_USAGE;
    }
    st = lfac_conform_run(&fs.src, role, keys, n_keys, &rep);
    lfac_filesrc_close(&fs);
    free(keys);
    if (st != LFAC_OK) {
        fprintf(stderr, "lfacconform: %s\n", lfac_status_str(st));
        return EXIT_USAGE;
    }

    if (json) {
        printf("{\"role\":\"%s\",\"verdict\":\"%s\",\"rules_implemented\":%d,"
               "\"rules_total\":%d,",
               role == LFAC_ROLE_WRITER ? "writer" : "reader", rep.verdict, rep.implemented,
               LFAC_RULE_COUNT);
        json_list(&rep, LFAC_RULE_PASS, "pass", NULL);
        putchar(',');
        json_list(&rep, LFAC_RULE_FAIL, "fail", "detail");
        putchar(',');
        json_list(&rep, LFAC_RULE_NOT_EVALUATED, "not_evaluated", "blocked_by");
        putchar(',');
        json_list(&rep, LFAC_RULE_NOT_IMPLEMENTED, "not_implemented", NULL);
        printf("}\n");
    } else {
        static const char *const label[] = {"pass", "FAIL", "not evaluated", "not implemented"};
        for (i = 0; i < LFAC_RULE_COUNT; i++) {
            const lfac_rule_report *r = &rep.rules[i];
            printf("%-26s %-15s %s\n", r->name, label[r->result], r->detail);
        }
        printf("\nverdict: %s (%d of %d rules implemented, role: %s)\n", rep.verdict,
               rep.implemented, LFAC_RULE_COUNT,
               role == LFAC_ROLE_WRITER ? "writer" : "reader");
    }

    if (strcmp(rep.verdict, "conforming") == 0) {
        return 0;
    }
    return strcmp(rep.verdict, "incomplete") == 0 ? EXIT_INCOMPLETE : EXIT_NONCONFORMING;
}
