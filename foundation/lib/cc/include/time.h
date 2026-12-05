#ifndef _CC_TIME_H
#define _CC_TIME_H
#include <stddef.h>

typedef long long time_t;
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

/* The RTC; on a machine without one, the seconds since boot. UTC only. */
time_t time(time_t *out);
struct tm *localtime(const time_t *t);
char *ctime(const time_t *t);

#endif
