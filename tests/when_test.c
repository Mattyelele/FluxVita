#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "when.h"

int main(void)
{
    assert(when_parse("1970-01-01T00:00:01Z") == 1);
    assert(when_parse("2026-11-30T22:13:05.123Z") == 1796076785LL);
    assert(when_parse("2026-11-30T23:13:05+01:00") == 1796076785LL);
    assert(when_parse("2024-02-29T00:00:00.000000+00:00") == 1709164800LL);
    assert(!when_parse("") && !when_parse("soon") && !when_parse("2026-13-01T00:00:00Z"));

    LocalTime now = {2027, 1, 1, 0, 30}, t = {2027, 1, 1, 0, 5};
    char s[64];
    when_format(s, sizeof(s), &t, &now, 1, true);
    assert(!strcmp(s, "Today 00:05"));
    when_format(s, sizeof(s), &t, &now, 1, false);
    assert(!strcmp(s, "Today 12:05 AM"));
    t = (LocalTime){2026, 12, 31, 21, 5};
    when_format(s, sizeof(s), &t, &now, 1, false);
    assert(!strcmp(s, "Yesterday 9:05 PM"));
    assert(!when_same_day(&t, &now));
    t = (LocalTime){2026, 11, 28, 12, 0};
    when_format(s, sizeof(s), &t, &now, 1, true);
    assert(!strcmp(s, "28/11/2026 12:00"));
    when_format(s, sizeof(s), &t, &now, 2, false);
    assert(!strcmp(s, "11/28/2026 12:00 PM"));
    when_format(s, sizeof(s), &t, &now, 0, true);
    assert(!strcmp(s, "2026-11-28 12:00"));
    puts("PASS time");
    return 0;
}
