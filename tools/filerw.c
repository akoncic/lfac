/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/* fseeko takes 64-bit offsets, which files over 4 GiB need. It is POSIX,
 * not C11, so the tools ask for it here. */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include "filerw.h"

#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

static int rw_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    lfac_filerw *fw = ctx;
    if (fseeko(fw->f, (off_t)off, SEEK_SET) != 0) {
        return 1;
    }
    return fread(dst, 1, len, fw->f) == len ? 0 : 1;
}

static int rw_write(void *ctx, uint64_t off, const void *data, size_t len)
{
    lfac_filerw *fw = ctx;
    /* The seek also satisfies C's rule that a read and a write on one
     * stream are separated by a positioning call. */
    if (off > fw->rw.src.size || len > fw->rw.src.size - off ||
        fseeko(fw->f, (off_t)off, SEEK_SET) != 0) {
        return 1;
    }
    return fwrite(data, 1, len, fw->f) == len ? 0 : 1;
}

int lfac_filerw_open(lfac_filerw *fw, const char *path)
{
    off_t size;

    fw->f = fopen(path, "r+b");
    if (fw->f == NULL) {
        return 1;
    }
    if (fseeko(fw->f, 0, SEEK_END) != 0 || (size = ftello(fw->f)) < 0) {
        fclose(fw->f);
        fw->f = NULL;
        return 1;
    }
    fw->rw.src.read = rw_read;
    fw->rw.src.ctx = fw;
    fw->rw.src.size = (uint64_t)size;
    fw->rw.write = rw_write;
    return 0;
}

int lfac_filerw_close(lfac_filerw *fw)
{
    int rc = 0;
    if (fw->f != NULL) {
        rc = fclose(fw->f) != 0;
        fw->f = NULL;
    }
    return rc;
}

int lfac_copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    char buf[65536];
    size_t n;
    int ok = in != NULL && out != NULL;

    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) {
        ok = fwrite(buf, 1, n, out) == n;
    }
    if (in != NULL) {
        ok = !ferror(in) && ok;
        fclose(in);
    }
    if (out != NULL && fclose(out) != 0) {
        ok = 0;
    }
    return ok ? 0 : 1;
}

static int hex16(const char *s, uint8_t out[16])
{
    int i;
    for (i = 0; i < 32; i++) {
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

int lfac_keyfile_read(const char *path, lfac_key **out, size_t *n)
{
    FILE *f = fopen(path, "r");
    lfac_key *keys = NULL;
    size_t count = 0, cap = 0;
    char line[256];
    int lineno = 0, bad = 0;

    if (f == NULL) {
        return -1;
    }
    while (!bad && fgets(line, sizeof line, f) != NULL) {
        char *p = line, *q;
        size_t len;

        lineno++;
        len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                           line[len - 1] == ' ' || line[len - 1] == '\t')) {
            line[--len] = '\0';
        }
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '#') {
            continue;
        }
        /* Exactly: 32 hex digits, white space, 32 hex digits. */
        q = p + 32;
        if (strlen(p) < 65 || (*q != ' ' && *q != '\t')) {
            bad = lineno;
            break;
        }
        while (*q == ' ' || *q == '\t') {
            q++;
        }
        if (count == cap) {
            lfac_key *grown;
            cap = cap ? cap * 2 : 16;
            grown = realloc(keys, cap * sizeof *grown);
            if (grown == NULL) {
                bad = -1;
                break;
            }
            keys = grown;
        }
        if (strlen(q) != 32 || !hex16(p, keys[count].key_id) || !hex16(q, keys[count].key)) {
            bad = lineno;
            break;
        }
        count++;
    }
    if (!bad && ferror(f)) {
        bad = -1;
    }
    fclose(f);
    if (bad) {
        free(keys);
        return bad;
    }
    if (keys == NULL) {
        keys = malloc(sizeof *keys); /* an empty key file is a valid one */
        if (keys == NULL) {
            return -1;
        }
    }
    *out = keys;
    *n = count;
    return 0;
}
