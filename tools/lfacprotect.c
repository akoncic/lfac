/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacprotect and lfacunprotect: the protection pass of A.6.
 *
 * One source file builds both. They differ in which way the pass runs.
 *
 * "In place" describes the bytes, not the file handling. The pass changes bytes where they are and moves none. But neither
 * tool ever works on the only copy of a file: `in out` copies and
 * modifies the copy, and --in-place modifies a temporary copy and renames
 * it over the original. An interrupted run therefore never leaves a file
 * whose header claims protection its payload does not have.
 *
 * Exit status: 0 done, 2 the file or the keys were refused, 3 usage or
 * I/O error.
 */
#define _POSIX_C_SOURCE 200809L /* getpid */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "filerw.h"

#define EXIT_REJECTED 2
#define EXIT_USAGE 3

#ifdef LFAC_UNPROTECT
#define TOOL "lfacunprotect"
#else
#define TOOL "lfacprotect"
#endif

static void usage(void)
{
#ifdef LFAC_UNPROTECT
    fputs("usage: lfacunprotect --keys <file> (<in> <out> | --in-place <file>)\n", stderr);
#else
    fputs("usage: lfacprotect --keys <file> [--scheme full|subsample[=N]] [--nonce <hex>]\n"
          "                   (<in> <out> | --in-place <file>)\n"
          "  --keys    one line per key slot, in key_ids order: <key_id hex> <key hex>\n"
          "  --scheme  full (the default) or subsample, with N bytes per packet (default 16)\n"
          "  --nonce   16 hex digits. Without it 8 random bytes are taken and printed\n",
          stderr);
#endif
}

#ifndef LFAC_UNPROTECT
static int parse_nonce(const char *s, uint8_t out[8])
{
    int i;
    if (strlen(s) != 16) {
        return 0;
    }
    for (i = 0; i < 16; i++) {
        const char c = s[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) {
            return 0;
        }
        out[i / 2] = (uint8_t)(i % 2 ? out[i / 2] | v : v << 4);
    }
    return 1;
}

/* Eight bytes from the operating system's random source. */
static int random_nonce(uint8_t out[8])
{
    FILE *f = fopen("/dev/urandom", "rb");
    const int ok = f != NULL && fread(out, 1, 8, f) == 8;
    if (f != NULL) {
        fclose(f);
    }
    return ok;
}
#endif

int main(int argc, char **argv)
{
    const char *keys_path = NULL, *in = NULL, *out = NULL, *in_place = NULL;
    lfac_key *keys = NULL;
    size_t n_keys = 0;
    lfac_filerw fw;
    lfac_status st;
    char *work = NULL;
    int i, rc, status = EXIT_USAGE;
#ifndef LFAC_UNPROTECT
    lfac_protect_params params;
    int have_nonce = 0;

    memset(&params, 0, sizeof params);
    params.scheme = LFAC_SCHEME_FULL;
#endif

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--keys") == 0 && i + 1 < argc) {
            keys_path = argv[++i];
        } else if (strcmp(a, "--in-place") == 0 && i + 1 < argc) {
            in_place = argv[++i];
#ifndef LFAC_UNPROTECT
        } else if (strcmp(a, "--nonce") == 0 && i + 1 < argc) {
            if (!parse_nonce(argv[++i], params.nonce)) {
                fputs(TOOL ": --nonce takes 16 hex digits\n", stderr);
                return EXIT_USAGE;
            }
            have_nonce = 1;
        } else if (strcmp(a, "--scheme") == 0 && i + 1 < argc) {
            const char *s = argv[++i];
            if (strcmp(s, "full") == 0) {
                params.scheme = LFAC_SCHEME_FULL;
                params.subsample_enc_len = 0;
            } else if (strncmp(s, "subsample", 9) == 0 && (s[9] == '\0' || s[9] == '=')) {
                char *end = NULL;
                const long n = s[9] == '=' ? strtol(s + 10, &end, 10) : 16;
                /* A.6: at least 16, and it is a u16. */
                if ((end != NULL && (*end != '\0' || end == s + 10)) || n < 16 || n > 65535) {
                    fputs(TOOL ": subsample length must be from 16 to 65535\n", stderr);
                    return EXIT_USAGE;
                }
                params.scheme = LFAC_SCHEME_SUBSAMPLE;
                params.subsample_enc_len = (uint16_t)n;
            } else {
                usage();
                return EXIT_USAGE;
            }
#endif
        } else if (a[0] == '-') {
            usage();
            return EXIT_USAGE;
        } else if (in == NULL) {
            in = a;
        } else if (out == NULL) {
            out = a;
        } else {
            usage();
            return EXIT_USAGE;
        }
    }
    if (keys_path == NULL || (in_place != NULL ? in != NULL : (in == NULL || out == NULL))) {
        usage();
        return EXIT_USAGE;
    }
    rc = lfac_keyfile_read(keys_path, &keys, &n_keys);
    if (rc != 0) {
        if (rc < 0) {
            fprintf(stderr, TOOL ": cannot read %s\n", keys_path);
        } else {
            fprintf(stderr, TOOL ": %s, line %d: expected <key_id hex> <key hex>\n", keys_path, rc);
        }
        return EXIT_USAGE;
    }
#ifndef LFAC_UNPROTECT
    if (!have_nonce) {
        if (!random_nonce(params.nonce)) {
            fputs(TOOL ": cannot read the system random source\n", stderr);
            goto done;
        }
        /* Printed so that the run can be reproduced. */
        printf("nonce ");
        for (i = 0; i < 8; i++) {
            printf("%02x", params.nonce[i]);
        }
        printf("\n");
    }
    params.keys = keys;
    params.n_keys = n_keys;
#endif

    /* The pass always runs on a copy. */
    if (in_place != NULL) {
        const size_t n = strlen(in_place) + 32;
        work = malloc(n);
        if (work == NULL) {
            goto done;
        }
        snprintf(work, n, "%s.tmp-%ld", in_place, (long)getpid());
        in = in_place;
    } else {
        work = malloc(strlen(out) + 1);
        if (work == NULL) {
            goto done;
        }
        strcpy(work, out);
    }
    if (lfac_copy_file(in, work) != 0) {
        fprintf(stderr, TOOL ": cannot copy %s to %s\n", in, work);
        remove(work);
        goto done;
    }
    if (lfac_filerw_open(&fw, work) != 0) {
        fprintf(stderr, TOOL ": cannot open %s\n", work);
        remove(work);
        goto done;
    }
#ifdef LFAC_UNPROTECT
    st = lfac_unprotect(&fw.rw, keys, n_keys);
#else
    st = lfac_protect(&fw.rw, &params);
#endif
    if (lfac_filerw_close(&fw) != 0 && st == LFAC_OK) {
        st = LFAC_ERR_IO;
    }
    if (st != LFAC_OK) {
        remove(work);
        if (st == LFAC_ERR_REJECTED) {
#ifdef LFAC_UNPROTECT
            fputs("rejected: the file is not protected, or its footer or directories are "
                  "unsound\n", stderr);
#else
            fputs("rejected: the file is already protected, the keys do not fit its key "
                  "slots, its footer or directories are unsound, or an encrypted chunk "
                  "would begin with the zstd magic\n", stderr);
#endif
            status = EXIT_REJECTED;
        } else if (st == LFAC_ERR_NO_KEY) {
            fputs("rejected: the key file does not hold every key the file names\n", stderr);
            status = EXIT_REJECTED;
        } else if (st == LFAC_ERR_IO || st == LFAC_ERR_NOMEM) {
            fprintf(stderr, TOOL ": %s\n", lfac_status_str(st));
        } else {
            fprintf(stderr, "rejected: %s\n", lfac_status_str(st));
            status = EXIT_REJECTED;
        }
        goto done;
    }
    if (in_place != NULL && rename(work, in_place) != 0) {
        fprintf(stderr, TOOL ": cannot replace %s\n", in_place);
        remove(work);
        goto done;
    }
    status = 0;
done:
    free(work);
    free(keys);
    return status;
}
