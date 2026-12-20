#ifndef FOUNDATION_SYS_H
#define FOUNDATION_SYS_H
/* libsgc sleeps in ticks; a Foundation tick is about one VDP frame. */
#include <unistd.h>
#define fnd_sys_sleep(ticks) usleep((ticks) * 16000)
#endif
