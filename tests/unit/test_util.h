/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * Minimal test support. A failed check prints where it failed and the test
 * keeps going, so one run reports every failure in the file.
 */
#ifndef LFAC_TEST_UTIL_H
#define LFAC_TEST_UTIL_H

#include <stdio.h>

static int lfac_test_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
            lfac_test_failures++;                                            \
        }                                                                    \
    } while (0)

#define TEST_RESULT() (lfac_test_failures == 0 ? 0 : 1)

#endif /* LFAC_TEST_UTIL_H */
