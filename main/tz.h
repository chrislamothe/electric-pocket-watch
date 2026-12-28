#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Time zones: the list behind Settings > Time > Time zone, and when each of them changes its clocks.
 *
 * Built in, because the watch has no other source: the rules are those of the IANA time zone database 2026f, valid
 * from 2027 on. British Columbia, Alberta, Manitoba and Morocco stopped changing their clocks in 2026, so this does
 * happen. A country that changes its rules needs a new version; until then, and for places with rules of their own
 * (Cuba, Greenland, a few islands), there is "UTC offset".
 * tests/host/test_tz.c checks every zone up to 2037, and warns in CI when the build machine's database disagrees.
 *
 * No libc time zone functions: they would need one global setting, and newlib does not read every rule.
 */
typedef struct {
    const char *id;             /* IANA name or "UTC+5": what NVS keeps */
    const char *name;           /* the city to pick on the watch */
    const char *note;           /* what it is called, or who else uses it */
    int16_t std_min;            /* standard time, minutes east of UTC */
    uint8_t region;
    uint8_t rule;               /* summer time (tz.c), 0 = none */
} tz_zone_t;

int tz_region_count(void);
const char *tz_region_name(int region);
const tz_zone_t *tz_region(int region, int *count);         /* its zones, west to east */

const tz_zone_t *tz_find(const char *id);                   /* NULL: no such zone */
const tz_zone_t *tz_default(void);                          /* until one has been picked */

/* Minutes east of UTC at that moment, summer time included. */
int tz_offset_min(const tz_zone_t *z, int64_t utc_s);

/* "UTC-8", "UTC+5:30" */
void tz_offset_text(int offset_min, char *buf, size_t len);

/* Days since 1970-01-01. */
int64_t tz_days(int year, int month, int day);
