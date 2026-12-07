/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * CHAP and SEEK construction, shared by the writer. Not installed.
 */
#ifndef LFAC_SRC_SEEK_INTERNAL_H
#define LFAC_SRC_SEEK_INTERNAL_H

#include "buf.h"
#include "lfac/lfac_read.h"
#include "lfac/lfac_write.h"

/* The CHAP body (A.7). seek_entry is derived from start_ms and the
 * quantum. */
void lfac_chap_build(const lfac_chapter *chapters, size_t n, uint32_t quantum_ms,
                     lfac_buf *out);

/*
 * The SEEK body (A.11). With the nominal pre-roll fixed, it is a pure
 * function of duration_ms, quantum_ms, the chapter starts and the record
 * lengths in AUDI. `audi` is a source over AUDI's body alone, holding
 * n_records records.
 */
lfac_status lfac_seek_build(const lfac_source *audi, uint64_t n_records, uint64_t duration_ms,
                            uint32_t quantum_ms, const lfac_chapter *chapters, size_t n_chapters,
                            lfac_buf *out);

#endif /* LFAC_SRC_SEEK_INTERNAL_H */
