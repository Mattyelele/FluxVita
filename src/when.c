#include "when.h"
#include <stdio.h>

/* Days since 1970-01-01 (Howard Hinnant's days_from_civil). */
static long long days(int y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

long long when_parse(const char *iso)
{
    int y, mo, d, h, mi, s, used = 0;
    if (sscanf(iso, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &s, &used) != 6 || !used)
        return 0;
    if (y < 1970 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 60)
        return 0;
    long long t = days(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
    const char *z = iso + used;
    if (*z == '.')
        for (z++; *z >= '0' && *z <= '9'; z++)
            ;
    int zh, zm;
    if ((*z == '+' || *z == '-') && sscanf(z + 1, "%2d:%2d", &zh, &zm) == 2)
        t -= (*z == '+' ? 1 : -1) * (zh * 3600 + zm * 60);
    return t;
}

bool when_same_day(const LocalTime *a, const LocalTime *b)
{
    return a->year == b->year && a->month == b->month && a->day == b->day;
}

void when_format(char *out, size_t size, const LocalTime *t, const LocalTime *now,
                 int date_order, bool clock24)
{
    char clock[16], date[40];
    if (clock24)
        snprintf(clock, sizeof(clock), "%02d:%02d", t->hour, t->minute);
    else
        snprintf(clock, sizeof(clock), "%d:%02d %s", t->hour % 12 ? t->hour % 12 : 12,
                 t->minute, t->hour < 12 ? "AM" : "PM");

    long long ago = days(now->year, now->month, now->day) - days(t->year, t->month, t->day);
    if (ago == 0)
        snprintf(date, sizeof(date), "Today");
    else if (ago == 1)
        snprintf(date, sizeof(date), "Yesterday");
    else if (date_order == 1)
        snprintf(date, sizeof(date), "%02d/%02d/%d", t->day, t->month, t->year);
    else if (date_order == 2)
        snprintf(date, sizeof(date), "%02d/%02d/%d", t->month, t->day, t->year);
    else
        snprintf(date, sizeof(date), "%d-%02d-%02d", t->year, t->month, t->day);
    snprintf(out, size, "%s %s", date, clock);
}
