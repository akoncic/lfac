/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * lfacpack: build an LFAC file from a packaging input with the C writer.
 *
 * This is a support tool, not one of the format's user tools. It exists so
 * that the C writer and tests/gen can be given the same packaging input
 * and compared byte for byte. lfacenc hands its packaging input to the
 * same writer.
 *
 * Exit status: 0 written (or, with --check-only, accepted), 2 the input
 * was rejected, 3 usage or I/O error.
 */
#include <stdio.h>
#include <string.h>

#include "filerw.h"
#include "pkginput.h"

#define EXIT_REJECTED 2
#define EXIT_USAGE 3

static void usage(void)
{
    fputs("usage: lfacpack --check-only <input-directory>\n"
          "       lfacpack <input-directory> <output>\n",
          stderr);
}

static int sink_write(void *ctx, const void *data, size_t len)
{
    return fwrite(data, 1, len, ctx) == len ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *dir = NULL, *out_path = NULL;
    int check_only = 0, i, status = EXIT_USAGE;
    pkg_input in;
    pkg_error err;
    pkg_result r;
    lfac_sink sink;
    lfac_status st;
    FILE *out;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check-only") == 0) {
            check_only = 1;
        } else if (argv[i][0] == '-') {
            usage();
            return EXIT_USAGE;
        } else if (dir == NULL) {
            dir = argv[i];
        } else if (out_path == NULL) {
            out_path = argv[i];
        } else {
            usage();
            return EXIT_USAGE;
        }
    }
    if (dir == NULL || (check_only ? out_path != NULL : out_path == NULL)) {
        usage();
        return EXIT_USAGE;
    }

    r = pkg_load(dir, &in, &err);
    if (r == PKG_REJECTED) {
        fprintf(stderr, "rejected, class %d: %s\n", err.cls, err.reason);
        status = EXIT_REJECTED;
        goto done;
    }
    if (r != PKG_OK) {
        fprintf(stderr, "lfacpack: %s\n", err.reason);
        goto done;
    }
    if (check_only) {
        switch (pkg_core_check(&in)) {
        case PKG_CORE_FITS:
            status = 0;
            break;
        case PKG_CORE_META_CAP:
            fputs("rejected, class 3: META body exceeds 262 144 bytes (META-BODY-CAP)\n", stderr);
            status = EXIT_REJECTED;
            break;
        case PKG_CORE_TOO_BIG:
            fputs("rejected, class 3: navigation core exceeds 2 MiB (HDR-CORE-BOUND)\n", stderr);
            status = EXIT_REJECTED;
            break;
        default:
            fputs("lfacpack: cannot encode META\n", stderr);
        }
        goto done;
    }
    out = fopen(out_path, "wb");
    if (out == NULL) {
        fprintf(stderr, "lfacpack: cannot create %s\n", out_path);
        goto done;
    }
    sink.write = sink_write;
    sink.ctx = out;
    st = lfac_write_canonical(&in.w, &sink);
    if (fclose(out) != 0 && st == LFAC_OK) {
        st = LFAC_ERR_IO;
    }
    if (st == LFAC_ERR_REJECTED) {
        /* A writer that refuses leaves no file behind. */
        remove(out_path);
        fputs("rejected, class 3: the file would exceed a META cap or the 2 MiB core bound\n",
              stderr);
        status = EXIT_REJECTED;
    } else if (st != LFAC_OK) {
        remove(out_path);
        fprintf(stderr, "lfacpack: %s\n", lfac_status_str(st));
    } else if (in.has_protect) {
        /* The protected form is the canonical file with A.6's pass
         * applied, which is also what lfacprotect does to it. */
        lfac_filerw fw;
        if (lfac_filerw_open(&fw, out_path) != 0) {
            fprintf(stderr, "lfacpack: cannot reopen %s\n", out_path);
            remove(out_path);
            goto done;
        }
        st = lfac_protect(&fw.rw, &in.protect);
        if (lfac_filerw_close(&fw) != 0 && st == LFAC_OK) {
            st = LFAC_ERR_IO;
        }
        if (st == LFAC_ERR_REJECTED) {
            remove(out_path);
            fputs("rejected, class 3: an encrypted chunk begins with the zstd magic "
                  "(CHUNK-ENC-CONJUNCTION)\n", stderr);
            status = EXIT_REJECTED;
        } else if (st != LFAC_OK) {
            remove(out_path);
            fprintf(stderr, "lfacpack: %s\n", lfac_status_str(st));
        } else {
            status = 0;
        }
    } else {
        status = 0;
    }

done:
    pkg_free(&in);
    return status;
}
