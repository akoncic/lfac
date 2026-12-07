/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * A local file opened for reading and writing in place, and the key file
 * format the tools share.
 */
#ifndef LFAC_TOOLS_FILERW_H
#define LFAC_TOOLS_FILERW_H

#include <stdio.h>

#include "lfac/lfac_protect.h"

typedef struct lfac_filerw {
    FILE *f;
    lfac_rw rw;
} lfac_filerw;

/* Returns 0 on success. The file must exist: it is never created or
 * grown. */
int lfac_filerw_open(lfac_filerw *fw, const char *path);
/* Returns 0 if everything written reached the file. */
int lfac_filerw_close(lfac_filerw *fw);

/* Copy a whole file. Returns 0 on success. */
int lfac_copy_file(const char *from, const char *to);

/*
 * Read a key file: one line per key, "<key_id hex> <key hex>", 32 hex
 * digits each. Blank lines and lines starting with # are skipped. On
 * success returns 0 and the caller frees *out. On failure returns the
 * 1-based number of the line that is wrong, or -1 if the file cannot be
 * read.
 */
int lfac_keyfile_read(const char *path, lfac_key **out, size_t *n);

#endif /* LFAC_TOOLS_FILERW_H */
