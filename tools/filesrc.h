/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * A byte source over a local file, shared by the command-line tools.
 */
#ifndef LFAC_TOOLS_FILESRC_H
#define LFAC_TOOLS_FILESRC_H

#include <stdio.h>

#include "lfac/lfac_read.h"

typedef struct lfac_filesrc {
    FILE *f;
    FILE *trace; /* when set, every range asked for is logged here */
    lfac_source src;
} lfac_filesrc;

/* Returns 0 on success. On failure nothing is left open. */
int lfac_filesrc_open(lfac_filesrc *fs, const char *path);
void lfac_filesrc_close(lfac_filesrc *fs);

#endif /* LFAC_TOOLS_FILESRC_H */
