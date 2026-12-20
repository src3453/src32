/* Linux system calls on SRC32 without a C library (doc/spec_ABI.md §12). */
#ifndef SYS_H
#define SYS_H

typedef unsigned int u32;
typedef unsigned long size_t;
typedef long ssize_t;
typedef unsigned long long u64;
typedef long long s64;

#define SYS_getcwd 17
#define SYS_dup3 24
#define SYS_mkdirat 34
#define SYS_mount 40
#define SYS_chdir 49
#define SYS_openat 56
#define SYS_close 57
#define SYS_pipe2 59
#define SYS_getdents64 61
#define SYS_read 63
#define SYS_write 64
#define SYS_pwrite64 68
#define SYS_pread64 67
#define SYS_exit 93
#define SYS_exit_group 94
#define SYS_set_tid_address 96
#define SYS_sched_yield 124
#define SYS_kill 129
#define SYS_rt_sigaction 134
#define SYS_reboot 142
#define SYS_uname 160
#define SYS_getpid 172
#define SYS_munmap 215
#define SYS_clone 220
#define SYS_execve 221
#define SYS_mmap2 222
#define SYS_mprotect 226
#define SYS_ppoll_time64 414
#define SYS_waitid 95
#define SYS_clock_gettime64 403
#define SYS_clock_nanosleep_time64 407

static inline long syscall6(long n, long a, long b, long c, long d, long e, long f) {
  register long r1 __asm__("r1") = a;
  register long r2 __asm__("r2") = b;
  register long r3 __asm__("r3") = c;
  register long r4 __asm__("r4") = d;
  register long r5 __asm__("r5") = e;
  register long r6 __asm__("r6") = f;
  register long r8 __asm__("r8") = n;
  __asm__ volatile("SYSCALL 0" : "+r"(r1) : "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r6), "r"(r8) : "memory");
  return r1;
}
#define sc0(n) syscall6(n, 0, 0, 0, 0, 0, 0)
#define sc1(n, a) syscall6(n, (long)(a), 0, 0, 0, 0, 0)
#define sc2(n, a, b) syscall6(n, (long)(a), (long)(b), 0, 0, 0, 0)
#define sc3(n, a, b, c) syscall6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define sc4(n, a, b, c, d) syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define sc5(n, a, b, c, d, e) syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define sc6(n, a, b, c, d, e, f) \
  syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

#define AT_FDCWD (-100)
#define O_RDWR 2
#define O_NOCTTY 0400
#define O_CREAT 0100
#define O_DIRECTORY 0200000
#define SIGCHLD 17
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGILL 4
#define SA_SIGINFO 4
#define SA_RESTART 0x10000000

struct sigaction { void (*handler)(int, void *, void *); unsigned long flags; void (*restorer)(void); u32 mask[2]; };

struct timespec64 { s64 sec; s64 nsec; };  /* __kernel_timespec */

#endif
