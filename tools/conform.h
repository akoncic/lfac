/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * The conformance checker behind lfacconform (A.15).
 *
 * It does its own raw parsing and does not go through the library's
 * reader. A reader stops at the first hard failure. A conformance tool has
 * to carry on and report every rule, so the two have different shapes.
 */
#ifndef LFAC_TOOLS_CONFORM_H
#define LFAC_TOOLS_CONFORM_H

#include "lfac/lfac_protect.h"
#include "lfac/lfac_read.h"

#define LFAC_RULE_COUNT 56 /* A.15 names 56 rules */

/* A.15: a tool judges a file as a writer's output (the default, every rule
 * at its strictest) or reports what a conforming reader does with it. */
typedef enum lfac_role { LFAC_ROLE_WRITER, LFAC_ROLE_READER } lfac_role;

typedef enum lfac_rule_result {
    LFAC_RULE_PASS,
    LFAC_RULE_FAIL,
    /* A rule it needs failed, a required section it reads is missing, or
     * keys were not supplied. Never a pass (A.15). */
    LFAC_RULE_NOT_EVALUATED,
    /* The rule has no implementation. Not one of A.15's results. Every
     * rule has one, so this never appears: it is kept so
     * that a rule added to A.15 later shows up as missing, not as a pass. */
    LFAC_RULE_NOT_IMPLEMENTED
} lfac_rule_result;

typedef struct lfac_rule_report {
    const char *name;
    lfac_rule_result result;
    /* For a failure, what failed. For not evaluated, what blocked it. For a
     * pass, empty, or the parts that could not be evaluated. */
    char detail[200];
} lfac_rule_report;

typedef struct lfac_conform_report {
    lfac_rule_report rules[LFAC_RULE_COUNT];
    /* A.15's file verdicts, taken over the rules that are implemented:
     * "conforming", "non-conforming" or "incomplete". */
    const char *verdict;
    int implemented;
} lfac_conform_report;

/*
 * Evaluate every implemented rule. Returns LFAC_OK when the report is
 * filled in, whatever the verdict. Returns an error only when the tool
 * itself could not run (a read failed, memory ran out).
 */
/* keys may be NULL. Rules that read ciphertext come back "not evaluated"
 * for whatever the supplied keys do not cover (A.15). */
lfac_status lfac_conform_run(const lfac_source *src, lfac_role role, const lfac_key *keys,
                             size_t n_keys, lfac_conform_report *report);

#endif /* LFAC_TOOLS_CONFORM_H */
