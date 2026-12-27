/* Which face a PWR press goes to (main/faces_fav.h). */
#include <stdio.h>
#include "faces_fav.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail++; } } while (0)

int main(void)
{
    /* Nothing saved: every face in order, then round again. */
    CHECK(fav_next(0, 8, 0) == 1);
    CHECK(fav_next(0, 8, 7) == 0);

    /* Faces 2, 4 and 6 saved: only these, from a favorite or from any other face. */
    uint32_t m = 1u << 2 | 1u << 4 | 1u << 6;
    CHECK(fav_count(m, 8) == 3);
    CHECK(fav_has(m, 8, 4) && !fav_has(m, 8, 3) && !fav_has(m, 8, -1) && !fav_has(m, 8, 8));
    CHECK(fav_next(m, 8, 2) == 4);
    CHECK(fav_next(m, 8, 6) == 2);
    CHECK(fav_next(m, 8, 3) == 4);
    CHECK(fav_next(m, 8, 7) == 2);

    /* One saved: PWR goes there and stays there. */
    CHECK(fav_next(1u << 5, 8, 0) == 5);
    CHECK(fav_next(1u << 5, 8, 5) == 5);

    /* Only faces this build doesn't have (saved by a newer version): same as nothing saved. */
    CHECK(fav_count(1u << 9, 8) == 0);
    CHECK(fav_next(1u << 9, 8, 3) == 4);
    CHECK(fav_next(1u << 9 | 1u << 1, 8, 3) == 1);

    /* Every mask from every face: lands on a favorite, or on the next face when none is saved, and
     * pressing PWR once per favorite shows each of them once. */
    for (uint32_t mask = 0; mask < 256; mask++) {
        int n = mask ? fav_count(mask, 8) : 8;
        for (int cur = 0; cur < 8; cur++) {
            uint32_t seen = 0;
            int at = cur;
            for (int k = 0; k < n; k++) {
                at = fav_next(mask, 8, at);
                seen |= 1u << at;
            }
            CHECK(seen == (mask ? mask : 255u));
        }
    }

    /* 31 faces, the most the saved value holds. */
    CHECK(fav_next(1u << 30, 31, 0) == 30);
    CHECK(fav_next(0x7FFFFFFFu, 31, 30) == 0);

    printf("favorite faces: %s\n", s_fail ? "FAILED" : "all passed");
    return s_fail != 0;
}
