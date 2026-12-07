/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/* fseeko and ftello take 64-bit offsets, which files over 4 GiB need. They
 * are POSIX, not C11, so the tools ask for them here. liblfac itself does
 * no file I/O. */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "filesrc.h"

#include <sys/types.h>

static int file_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    lfac_filesrc *fs = ctx;

    if (fs->trace != NULL) {
        /* One line per range: offset and length, in decimal. The tests use
         * this to check which parts of a file a reader touches. */
        fprintf(fs->trace, "read %llu %llu\n", (unsigned long long)off,
                (unsigned long long)len);
    }
    if (fseeko(fs->f, (off_t)off, SEEK_SET) != 0) {
        return 1;
    }
    return fread(dst, 1, len, fs->f) == len ? 0 : 1;
}

int lfac_filesrc_open(lfac_filesrc *fs, const char *path)
{
    off_t size;

    fs->trace = NULL;
    fs->f = fopen(path, "rb");
    if (fs->f == NULL) {
        return 1;
    }
    if (fseeko(fs->f, 0, SEEK_END) != 0 || (size = ftello(fs->f)) < 0) {
        fclose(fs->f);
        fs->f = NULL;
        return 1;
    }
    fs->src.read = file_read;
    fs->src.ctx = fs;
    fs->src.size = (uint64_t)size;
    return 0;
}

void lfac_filesrc_close(lfac_filesrc *fs)
{
    if (fs->f != NULL) {
        fclose(fs->f);
        fs->f = NULL;
    }
}
