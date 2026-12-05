/* <time.h>, <sys/stat.h> and assert. UTC only. */
#include <errno.h>
#include <foundation/fnd.h>
#include <foundation/sys.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

time_t time(time_t *out) {
    time_t t = (uint32_t)fnd_sys_time_get(FND_TIME_RTC_LO) |
               (time_t)(uint32_t)fnd_sys_time_get(FND_TIME_RTC_HI) << 32;
    if (out)
        *out = t;
    return t;
}

static int leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }

struct tm *localtime(const time_t *t) {
    static struct tm tm;
    static const int month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned long long seconds = *t < 0 ? 0 : *t;
    unsigned days = seconds / 86400u, left = seconds % 86400u;
    tm.tm_hour = left / 3600u;
    tm.tm_min = left / 60u % 60u;
    tm.tm_sec = left % 60u;
    tm.tm_wday = (days + 4u) % 7u; /* 1970-01-01 was a Thursday */
    int year = 1970;
    while (days >= 365u + leap(year)) {
        days -= 365u + leap(year);
        ++year;
    }
    tm.tm_year = year - 1900;
    tm.tm_yday = days;
    int month = 0;
    for (;; ++month) {
        unsigned n = month_days[month] + (month == 1 && leap(year));
        if (days < n)
            break;
        days -= n;
    }
    tm.tm_mon = month;
    tm.tm_mday = days + 1;
    return &tm;
}

char *ctime(const time_t *t) {
    static char text[32];
    struct tm *tm = localtime(t);
    snprintf(text, sizeof text, "%.3s %.3s %2d %02d:%02d:%02d %d\n", "SunMonTueWedThuFriSat" + tm->tm_wday * 3,
             "JanFebMarAprMayJunJulAugSepOctNovDec" + tm->tm_mon * 3, tm->tm_mday, tm->tm_hour, tm->tm_min,
             tm->tm_sec, tm->tm_year + 1900);
    return text;
}

int stat(const char *path, struct stat *st) {
    fnd_stat_t got;
    fnd_status status = fnd_path_stat(path, &got);
    if (status != FND_OK) {
        errno = -status;
        return -1;
    }
    st->st_mode = got.mode;
    st->st_size = got.size_lo | (off_t)got.size_hi << 32;
    st->st_mtime = got.modified_sec_lo | (time_t)got.modified_sec_hi << 32;
    return 0;
}

void __assert_fail(const char *expression, const char *file, int line) {
    fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expression);
    abort();
}
