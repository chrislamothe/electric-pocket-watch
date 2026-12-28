#include "tz.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- summer time */

/* The clocks change on the week-th wday (0 = Sunday, week 5 = the last one) of a month, min minutes after its
 * 0:00 (more than a day is allowed: "Friday after the fourth Thursday"). In local time as shown before the
 * change, in Europe everywhere at the same moment, 1:00 UTC. Always by one hour. */
typedef struct {
    uint8_t month, week, wday;
    int16_t min;
} change_t;

typedef struct {
    change_t on, off;
    bool utc;
} rule_t;

enum { NO, US, EU, CL, EG, IL, LB, AU, NZ };

static const rule_t RULE[] = {
    [US] = {{3, 2, 0, 120}, {11, 1, 0, 120}, false},
    [EU] = {{3, 5, 0, 60}, {10, 5, 0, 60}, true},
    [CL] = {{9, 1, 6, 1440}, {4, 1, 6, 1440}, false},
    [EG] = {{4, 5, 5, 0}, {10, 5, 4, 1440}, false},
    [IL] = {{3, 4, 4, 1560}, {10, 5, 0, 120}, false},
    [LB] = {{3, 5, 0, 0}, {10, 5, 0, 0}, false},
    [AU] = {{10, 1, 0, 120}, {4, 1, 0, 180}, false},
    [NZ] = {{9, 5, 0, 120}, {4, 1, 0, 180}, false},
};

/* ---------------------------------------------------------------- the list */

enum { N_AMERICA, S_AMERICA, EUROPE, AFRICA, MIDDLE_EAST, ASIA, PACIFIC, FIXED, REGIONS };

static const char *const REGION[REGIONS] = {
    "North America", "South America", "Europe", "Africa", "Middle East", "Asia", "Australia, Pacific", "UTC offset",
};

#define H(h)      ((h) * 60)
#define UTC(s, h) {"UTC" s, "UTC" s, "no clock changes", H(h), FIXED, NO}

static const tz_zone_t ZONE[] = {
    {"Pacific/Honolulu",    "Honolulu",     "Hawaii",              H(-10), N_AMERICA, NO},
    {"America/Anchorage",   "Anchorage",    "Alaska",              H(-9),  N_AMERICA, US},
    {"America/Los_Angeles", "Los Angeles",  "Pacific",             H(-8),  N_AMERICA, US},
    {"America/Vancouver",   "Vancouver",    "British Columbia",    H(-7),  N_AMERICA, NO},
    {"America/Phoenix",     "Phoenix",      "Arizona",             H(-7),  N_AMERICA, NO},
    {"America/Denver",      "Denver",       "Mountain",            H(-7),  N_AMERICA, US},
    {"America/Edmonton",    "Calgary",      "Alberta, Regina",     H(-6),  N_AMERICA, NO},
    {"America/Mexico_City", "Mexico City",  "Guatemala",           H(-6),  N_AMERICA, NO},
    {"America/Chicago",     "Chicago",      "Central",             H(-6),  N_AMERICA, US},
    {"America/Winnipeg",    "Winnipeg",     "Manitoba",            H(-5),  N_AMERICA, NO},
    {"America/Panama",      "Panama",       "Jamaica, Cancun",     H(-5),  N_AMERICA, NO},
    {"America/New_York",    "New York",     "Eastern, Toronto",    H(-5),  N_AMERICA, US},
    {"America/Puerto_Rico", "San Juan",     "Puerto Rico",         H(-4),  N_AMERICA, NO},
    {"America/Halifax",     "Halifax",      "Atlantic, Bermuda",   H(-4),  N_AMERICA, US},
    {"America/St_Johns",    "St. John's",   "Newfoundland",        H(-3) - 30, N_AMERICA, US},

    {"America/Bogota",      "Bogota",       "Lima, Quito",         H(-5),  S_AMERICA, NO},
    {"America/Caracas",     "Caracas",      "La Paz, Manaus",      H(-4),  S_AMERICA, NO},
    {"America/Santiago",    "Santiago",     "Chile",               H(-4),  S_AMERICA, CL},
    {"America/Sao_Paulo",   "Sao Paulo",    "Rio, Asuncion",       H(-3),  S_AMERICA, NO},
    {"America/Argentina/Buenos_Aires", "Buenos Aires", "Montevideo", H(-3), S_AMERICA, NO},

    {"Atlantic/Azores",     "Azores",       "Ponta Delgada",       H(-1),  EUROPE, EU},
    {"Atlantic/Reykjavik",  "Reykjavik",    "Iceland",             H(0),   EUROPE, NO},
    {"Europe/London",       "London",       "Dublin, Lisbon",      H(0),   EUROPE, EU},
    {"Europe/Paris",        "Paris",        "Berlin, Madrid, Rome", H(1),  EUROPE, EU},
    {"Europe/Athens",       "Athens",       "Helsinki, Kyiv",      H(2),   EUROPE, EU},
    {"Europe/Istanbul",     "Istanbul",     "Turkey",              H(3),   EUROPE, NO},
    {"Europe/Moscow",       "Moscow",       "Minsk",               H(3),   EUROPE, NO},

    {"Africa/Casablanca",   "Casablanca",   "Morocco",             H(0),   AFRICA, NO},
    {"Africa/Accra",        "Accra",        "Dakar, Abidjan",      H(0),   AFRICA, NO},
    {"Africa/Lagos",        "Lagos",        "Algiers, Kinshasa",   H(1),   AFRICA, NO},
    {"Africa/Cairo",        "Cairo",        "Egypt",               H(2),   AFRICA, EG},
    {"Africa/Johannesburg", "Johannesburg", "Harare, Tripoli",     H(2),   AFRICA, NO},
    {"Africa/Nairobi",      "Nairobi",      "Addis Ababa",         H(3),   AFRICA, NO},

    {"Asia/Jerusalem",      "Jerusalem",    "Israel",              H(2),   MIDDLE_EAST, IL},
    {"Asia/Beirut",         "Beirut",       "Lebanon",             H(2),   MIDDLE_EAST, LB},
    {"Asia/Riyadh",         "Riyadh",       "Baghdad, Doha",       H(3),   MIDDLE_EAST, NO},
    {"Asia/Tehran",         "Tehran",       "Iran",                H(3) + 30, MIDDLE_EAST, NO},
    {"Asia/Dubai",          "Dubai",        "Muscat, Baku",        H(4),   MIDDLE_EAST, NO},

    {"Asia/Kabul",          "Kabul",        "Afghanistan",         H(4) + 30, ASIA, NO},
    {"Asia/Karachi",        "Karachi",      "Tashkent, Almaty",    H(5),   ASIA, NO},
    {"Asia/Kolkata",        "Delhi",        "India, Sri Lanka",    H(5) + 30, ASIA, NO},
    {"Asia/Kathmandu",      "Kathmandu",    "Nepal",               H(5) + 45, ASIA, NO},
    {"Asia/Dhaka",          "Dhaka",        "Bishkek",             H(6),   ASIA, NO},
    {"Asia/Yangon",         "Yangon",       "Myanmar",             H(6) + 30, ASIA, NO},
    {"Asia/Bangkok",        "Bangkok",      "Jakarta, Hanoi",      H(7),   ASIA, NO},
    {"Asia/Singapore",      "Singapore",    "Manila, Taipei",      H(8),   ASIA, NO},
    {"Asia/Shanghai",       "Shanghai",     "Beijing, Hong Kong",  H(8),   ASIA, NO},
    {"Asia/Tokyo",          "Tokyo",        "Japan",               H(9),   ASIA, NO},
    {"Asia/Seoul",          "Seoul",        "Korea",               H(9),   ASIA, NO},

    {"Australia/Perth",     "Perth",        "Western Australia",   H(8),   PACIFIC, NO},
    {"Australia/Darwin",    "Darwin",       "Northern Territory",  H(9) + 30, PACIFIC, NO},
    {"Australia/Adelaide",  "Adelaide",     "South Australia",     H(9) + 30, PACIFIC, AU},
    {"Australia/Brisbane",  "Brisbane",     "Queensland, Guam",    H(10),  PACIFIC, NO},
    {"Australia/Sydney",    "Sydney",       "Melbourne, Hobart",   H(10),  PACIFIC, AU},
    {"Pacific/Noumea",      "Noumea",       "Solomon Islands",     H(11),  PACIFIC, NO},
    {"Pacific/Auckland",    "Auckland",     "New Zealand",         H(12),  PACIFIC, NZ},
    {"Pacific/Fiji",        "Suva",         "Fiji",                H(12),  PACIFIC, NO},
    {"Pacific/Apia",        "Apia",         "Samoa, Tonga",        H(13),  PACIFIC, NO},

    UTC("-12", -12), UTC("-11", -11), UTC("-10", -10), UTC("-9", -9), UTC("-8", -8), UTC("-7", -7), UTC("-6", -6),
    UTC("-5", -5), UTC("-4", -4), UTC("-3", -3), UTC("-2", -2), UTC("-1", -1), UTC("+0", 0), UTC("+1", 1),
    UTC("+2", 2), UTC("+3", 3), UTC("+4", 4), UTC("+5", 5), UTC("+6", 6), UTC("+7", 7), UTC("+8", 8), UTC("+9", 9),
    UTC("+10", 10), UTC("+11", 11), UTC("+12", 12), UTC("+13", 13), UTC("+14", 14),
};
#define ZONES ((int)(sizeof(ZONE) / sizeof(ZONE[0])))

int tz_region_count(void) { return REGIONS; }

const char *tz_region_name(int region) { return region >= 0 && region < REGIONS ? REGION[region] : ""; }

const tz_zone_t *tz_region(int region, int *count)
{
    int first = 0, n = 0;
    while (first < ZONES && ZONE[first].region != region) {
        first++;
    }
    while (first + n < ZONES && ZONE[first + n].region == region) {
        n++;
    }
    *count = n;
    return n ? &ZONE[first] : NULL;
}

const tz_zone_t *tz_find(const char *id)
{
    for (int i = 0; id && i < ZONES; i++) {
        if (strcmp(ZONE[i].id, id) == 0) {
            return &ZONE[i];
        }
    }
    return NULL;
}

const tz_zone_t *tz_default(void) { return tz_find("America/Los_Angeles"); }

/* ---------------------------------------------------------------- offsets */

/* Days since 1970-01-01 (H. Hinnant). */
int64_t tz_days(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }

static int year_of(int64_t days)
{
    int y = 1970 + (int)floor_div(days * 400, 146097);          /* at most one off */
    while (tz_days(y, 1, 1) > days) {
        y--;
    }
    while (tz_days(y + 1, 1, 1) <= days) {
        y++;
    }
    return y;
}

/* UTC of a change; offset_min: what the clocks show before it. */
static int64_t change_at(int year, const change_t *c, bool utc, int offset_min)
{
    int64_t first = tz_days(year, c->month, 1);
    int len = (int)((c->month == 12 ? tz_days(year + 1, 1, 1) : tz_days(year, c->month + 1, 1)) - first);
    int wday = (int)((first + 4) % 7);                          /* 1970-01-01 was a Thursday */
    int day = (c->wday - wday + 7) % 7 + 7 * (c->week - 1);
    while (day >= len) {
        day -= 7;
    }
    return ((first + day) * 1440 + c->min - (utc ? 0 : offset_min)) * 60;
}

int tz_offset_min(const tz_zone_t *z, int64_t utc_s)
{
    if (z->rule == NO) {
        return z->std_min;
    }
    const rule_t *r = &RULE[z->rule];
    int year = year_of(floor_div(utc_s + z->std_min * 60, 86400));
    int64_t on = change_at(year, &r->on, r->utc, z->std_min);
    int64_t off = change_at(year, &r->off, r->utc, z->std_min + 60);
    bool summer = on < off ? utc_s >= on && utc_s < off : utc_s >= on || utc_s < off;
    return z->std_min + (summer ? 60 : 0);
}

void tz_offset_text(int offset_min, char *buf, size_t len)
{
    int m = offset_min < 0 ? -offset_min : offset_min;
    if (m % 60) {
        snprintf(buf, len, "UTC%c%d:%02d", offset_min < 0 ? '-' : '+', m / 60, m % 60);
    } else {
        snprintf(buf, len, "UTC%c%d", offset_min < 0 ? '-' : '+', m / 60);
    }
}
