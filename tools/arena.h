/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * A bump-free arena: every allocation is tracked and released together.
 * The packaging-input loader builds a tree of small objects that all live
 * exactly as long as the input does.
 */
#ifndef LFAC_TOOLS_ARENA_H
#define LFAC_TOOLS_ARENA_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef union arena_block {
    union arena_block *next;
    max_align_t align; /* keeps the payload aligned for any type */
} arena_block;

typedef struct arena {
    arena_block *head;
    int failed;
} arena;

/* Zeroed memory, or NULL with `failed` set. */
static inline void *arena_alloc(arena *a, size_t n)
{
    arena_block *b;
    if (n > SIZE_MAX - sizeof *b || (b = calloc(1, sizeof *b + n)) == NULL) {
        a->failed = 1;
        return NULL;
    }
    b->next = a->head;
    a->head = b;
    return b + 1;
}

static inline void arena_free(arena *a)
{
    while (a->head != NULL) {
        arena_block *next = a->head->next;
        free(a->head);
        a->head = next;
    }
}

#endif /* LFAC_TOOLS_ARENA_H */
