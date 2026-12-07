/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Load a packaging input directory (docs/packaging-input.md) and decide
 * whether a writer must refuse it.
 *
 * This is the C counterpart of tests/gen/lfacgen/pinput.py. The two share
 * no code and must reject exactly the same inputs. The three rejection
 * classes are the document's: 1 the input breaks the document, 2 a value
 * does not fit its field, 3 the file would fail an A.15 rule a writer
 * evaluates.
 */
#ifndef LFAC_TOOLS_PKGINPUT_H
#define LFAC_TOOLS_PKGINPUT_H

#include "arena.h"
#include "lfac/lfac_protect.h"
#include "lfac/lfac_write.h"

typedef struct pkg_input {
    arena a; /* owns everything below */
    lfac_write_input w;
    lfac_meta meta;
    lfac_chapter *chapters; /* also reachable as w.chapters */
    size_t n_chapters;
    uint64_t n_records; /* N, from the tiling walk over audio.packets */
    /* `protect`, when given: the writer writes the canonical file and the
     * protection pass is then applied to it (docs/packaging-input.md). */
    int has_protect;
    lfac_protect_params protect;
} pkg_input;

typedef enum pkg_result {
    PKG_OK = 0,
    PKG_REJECTED, /* err.cls is 1, 2 or 3 */
    PKG_ERROR     /* the loader itself failed: memory, or input.json unreadable as a file */
} pkg_result;

typedef struct pkg_error {
    pkg_result result;
    int cls;
    char reason[240];
} pkg_error;

pkg_result pkg_load(const char *directory, pkg_input *out, pkg_error *err);

/*
 * The writer's own refusals, without writing: the META cap and the 2 MiB
 * core bound. Every size ahead of AUDI is known from the input alone,
 * SEEK's included, since its length depends only on duration_ms and
 * quantum_ms (A.11).
 */
enum { PKG_CORE_FITS = 0, PKG_CORE_META_CAP, PKG_CORE_TOO_BIG, PKG_CORE_ERROR };
int pkg_core_check(const pkg_input *in);
void pkg_free(pkg_input *in);

#endif /* LFAC_TOOLS_PKGINPUT_H */
