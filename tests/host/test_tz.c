/* Host test for the time zones (main/tz.c): make -C tests/host */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "tz.h"
#include "tz_expect.h"

static int s_checks, s_failed;
#define CHECK(c)                                                        \
    do {                                                                \
        s_checks++;                                                     \
        if (!(c)) {                                                     \
            s_failed++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                               \
    } while (0)

#define START 1798416000LL      /* Dec 28, 2026 */
#define END   2145916800LL      /* Jan 1, 2038 */
#define N     ((int)(sizeof(EXPECT) / sizeof(EXPECT[0])))

/* Every zone against the IANA database, each half hour and each side of every change. */
static void test_rules(void)
{
    for (int i = 0; i < N; i++) {
        const tz_zone_t *z = tz_find(EXPECT[i].id);
        CHECK(z != NULL);
        if (!z) {
            continue;
        }
        int off = EXPECT[i].first, k = 0, bad = 0;
        for (long long t = START; t < END; t += 1800) {
            while (k < EXPECT[i].n && EXPECT[i].change[k].utc <= t) {
                long long c = EXPECT[i].change[k].utc;
                bad += tz_offset_min(z, c - 1) != off;
                off = EXPECT[i].change[k++].offset;
                bad += tz_offset_min(z, c) != off;
            }
            bad += tz_offset_min(z, t) != off;
            s_checks++;
        }
        if (bad || k != EXPECT[i].n) {
            s_failed++;
            printf("FAIL %s: %d wrong, %d of %d changes\n", z->id, bad, k, EXPECT[i].n);
        }
    }
}

static void test_list(void)
{
    int all = 0, cities = 0;
    for (int r = 0; r < tz_region_count(); r++) {
        int n;
        const tz_zone_t *z = tz_region(r, &n);
        CHECK(n > 0 && tz_region_name(r)[0]);
        for (int i = 0; i < n; i++, all++) {
            CHECK(z[i].region == r && tz_find(z[i].id) == &z[i]);
            CHECK(strlen(z[i].id) < 40 && z[i].name[0] && z[i].note[0]);        /* clock.c reads 40 bytes from NVS */
            CHECK(i == 0 || z[i].std_min >= z[i - 1].std_min);                  /* west to east */
            char txt[16];
            tz_offset_text(z[i].std_min, txt, sizeof(txt));
            if (strncmp(z[i].id, "UTC", 3) == 0) {
                CHECK(strcmp(z[i].id, txt) == 0 && tz_offset_min(&z[i], START + 200 * 86400) == z[i].std_min);
            } else {
                cities++;
            }
        }
    }
    CHECK(cities == N);
    printf("%d zones, %d of them cities\n", all, cities);
    CHECK(tz_default() && strcmp(tz_default()->id, "America/Los_Angeles") == 0);
    CHECK(tz_find("Mars/Olympus") == NULL && tz_find("") == NULL && tz_find(NULL) == NULL);
    char txt[16];
    tz_offset_text(330, txt, sizeof(txt));
    CHECK(strcmp(txt, "UTC+5:30") == 0);
    tz_offset_text(-210, txt, sizeof(txt));
    CHECK(strcmp(txt, "UTC-3:30") == 0);
    tz_offset_text(0, txt, sizeof(txt));
    CHECK(strcmp(txt, "UTC+0") == 0);
}

static void test_days(void)
{
    long long d = tz_days(1968, 1, 1);
    int y = 1968, m = 1, day = 1, bad = 0;
    for (; y < 2140; d++) {                                     /* counted day by day */
        bad += tz_days(y, m, day) != d;
        bool leap = (y % 4 == 0 && y % 100) || y % 400 == 0;
        static const int len[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        if (++day > len[m - 1] + (m == 2 && leap)) {
            day = 1;
            if (++m > 12) {
                m = 1;
                y++;
            }
        }
    }
    CHECK(bad == 0 && tz_days(1970, 1, 1) == 0 && tz_days(2027, 1, 1) == 20819);
}

/* The rules are built in, the world's are not: compare with the database of this machine for the next three
 * years. A difference is no failure (which of the two is older?), but someone should look. */
static void compare_with_this_machine(void)
{
    long long now = (long long)time(NULL);
    now = now < START ? START : now;
    int known = 0;
    for (int i = 0; i < N; i++) {
        char path[80];
        struct stat st;
        snprintf(path, sizeof(path), "/usr/share/zoneinfo/%s", EXPECT[i].id);
        if (stat(path, &st) != 0) {
            continue;
        }
        known++;
        setenv("TZ", EXPECT[i].id, 1);
        tzset();
        for (long long t = now; t < now + 3LL * 366 * 86400; t += 7200) {
            time_t tt = (time_t)t;
            struct tm tm;
            localtime_r(&tt, &tm);
            int ours = tz_offset_min(tz_find(EXPECT[i].id), t);
            if (tm.tm_gmtoff != ours * 60L) {
                printf("::warning file=main/tz.c,title=Time zones::%s: this machine's time zone database says UTC%+.2f h on "
                       "%04d-%02d-%02d, the watch %+.2f h. If the rules have changed: main/tz.c, then tools/tz_expect.py\n",
                       EXPECT[i].id, tm.tm_gmtoff / 3600.0, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, ours / 60.0);
                break;
            }
        }
    }
    printf("compared with this machine's database: %d zones\n", known);
}

int main(void)
{
    test_days();
    test_list();
    test_rules();
    printf("time zones: %d checks, %d failed\n", s_checks, s_failed);
    compare_with_this_machine();
    return s_failed ? 1 : 0;
}
