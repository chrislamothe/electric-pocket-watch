#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Favorite faces: one bit per face, bit i = entry i of the list in faces.c (31 faces at most). No bit
 * set = nothing saved, and every face is in the PWR rotation. Plain C, tested on the host (tests/host).
 */

/* Drops bits for faces this build does not have (a mask saved by a newer version). */
static inline uint32_t fav_valid(uint32_t mask, int count)
{
    return mask & ((1u << count) - 1u);
}

static inline bool fav_has(uint32_t mask, int count, int i)
{
    return i >= 0 && i < count && (fav_valid(mask, count) >> i & 1u);
}

static inline int fav_count(uint32_t mask, int count)
{
    int n = 0;
    for (uint32_t m = fav_valid(mask, count); m; m &= m - 1u) {
        n++;
    }
    return n;
}

/* The face a PWR press goes to from face cur, which need not be a favorite itself. Returns cur when
 * there is no other face to go to. */
static inline int fav_next(uint32_t mask, int count, int cur)
{
    bool all = fav_valid(mask, count) == 0;
    for (int k = 1; k < count; k++) {
        int i = (cur + k) % count;
        if (all || fav_has(mask, count, i)) {
            return i;
        }
    }
    return cur;
}
