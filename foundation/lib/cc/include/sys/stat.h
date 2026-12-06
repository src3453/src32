#ifndef _CC_SYS_STAT_H
#define _CC_SYS_STAT_H
#include <sys/types.h>
#include <time.h>

struct stat {
    unsigned st_mode;
    off_t st_size;
    time_t st_mtime;
};

int stat(const char *path, struct stat *st);

#endif
