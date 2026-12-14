/* Message times. Portable, so it is tested on a PC; the front end supplies the
 * conversion from UTC to the console's local time. */
#ifndef WHEN_H
#define WHEN_H

#include <stdbool.h>
#include <stddef.h>

typedef struct { int year, month, day, hour, minute; } LocalTime;

/* "2026-11-30T22:13:05.123Z" (or with +01:00) to seconds since 1970 UTC, 0 if
 * it isn't a time. */
long long when_parse(const char *iso);

bool when_same_day(const LocalTime *a, const LocalTime *b);

/* "Today 22:13", "Yesterday 9:05 PM" or "28/11/2026 18:00". date_order is
 * 0 year-month-day, 1 day/month/year, 2 month/day/year, as the Vita numbers them. */
void when_format(char *out, size_t size, const LocalTime *t, const LocalTime *now,
                 int date_order, bool clock24);

#endif
