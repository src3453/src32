/* The first user program of Linux on CPT32: a self test of the port, then a
 * small shell on the serial console. It needs no C library. */
#include "sys.h"

void *memset(void *d, int c, size_t n) { char *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, size_t n) { char *p = d; const char *q = s; while (n--) *p++ = *q++; return d; }
static int eq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }

static char out[512]; static size_t used; static long ofd = 1; /* where output goes */
static void flush(void) { size_t done = 0; while (done < used) { long r = sc3(SYS_write, ofd, out + done, used - done); if (r <= 0) break; done += r; } used = 0; }
static void put(const char *s) { while (*s) { if (used == sizeof out) flush(); out[used++] = *s++; } }
static void num(long v) { char b[12]; int i = 11; unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v; b[i] = 0; do b[--i] = '0' + u % 10; while (u /= 10); if (v < 0) b[--i] = '-'; put(b + i); }
static __attribute__((noreturn)) void exit_now(int code) { flush(); for (;;) sc1(SYS_exit_group, code); }

static long fork_(void) { return sc5(SYS_clone, SIGCHLD, 0, 0, 0, 0); }
/* wait4 does not exist here (32-bit time_t only), so use waitid and rebuild the wait4 status. */
static long wait_(long pid, int *status) {
  u32 si[32] = {0};
  long r = sc5(SYS_waitid, pid < 0 ? 0 : 1, pid < 0 ? 0 : pid, si, 4 /* WEXITED */, 0);
  if (r < 0) return r;
  if (status) *status = si[2] == 1 ? (int)(si[5] << 8) : (int)si[5];
  return si[3];
}

/* ---- self test ---- */
static int failed;
static void dbg(const char *tag, long v) {
  char b[16]; int i = 15; unsigned long u = v < 0 ? -v : v; b[i] = 0;
  do { b[--i] = '0' + u % 10; u /= 10; } while (u);
  if (v < 0) b[--i] = '-';
  put("  "); put(tag); put("="); put(b + i); put("\n");
}
static void check(const char *name, int ok) { put(ok ? "ok   " : "FAIL "); put(name); put("\n"); flush(); failed |= !ok; }

static volatile int got_sig, got_code; static void *volatile got_addr;
struct siginfo_head { int signo, err, code; void *addr; };
static void on_signal(int sig, void *info, void *uc) { got_sig = sig; (void)info; (void)uc; }

/* ucontext: flags, link, stack (3 words), then gpr[32], pc, status, orig_r1 */
static void on_fault(int sig, void *info, void *uc) {
  struct siginfo_head *si = info; u32 *pc = (u32 *)uc + 5 + 32;
  got_sig = sig; got_code = si->code; got_addr = si->addr;
  *pc += 4;  /* skip the faulting instruction */
}
static void catch(int sig, void (*fn)(int, void *, void *), unsigned long flags) {
  struct sigaction sa = {fn, flags, 0, {0, 0}};
  sc4(SYS_rt_sigaction, sig, &sa, 0, 8);
}

static volatile int shared = 1;
static int clone_value;
static char clone_stack[4096] __attribute__((aligned(8)));

static void test_registers(void) {
  /* Every register except R1 survives a system call. */
  u32 bad;
  __asm__ volatile(
      "ADDI R9, R0, 109\nADDI R10, R0, 110\nADDI R13, R0, 113\nADDI R20, R0, 120\n"
      "ADDI R27, R0, 127\nADDI R31, R0, 131\nADDI R8, R0, 172\nSYSCALL 0\n"
      "ADDI R9, R9, -109\nADDI R10, R10, -110\nADDI R13, R13, -113\nADDI R20, R20, -120\n"
      "ADDI R27, R27, -127\nADDI R31, R31, -131\nADDI R8, R8, -172\n"
      "OR %0, R9, R10\nOR %0, %0, R13\nOR %0, %0, R20\nOR %0, %0, R27\nOR %0, %0, R31\nOR %0, %0, R8"
      : "=&r"(bad) : : "r1", "r8", "r9", "r10", "r13", "r20", "r27", "r31", "memory");
  check("registers survive a system call", bad == 0);
}

static void test_fork(void) {
  int status = 0; long pid = fork_();
  if (pid == 0) { shared = 2; exit_now(shared == 2 ? 7 : 1); }
  long r = wait_(pid, &status);
  dbg("r", r); dbg("pid", pid); dbg("status", status); dbg("shared", shared);
  check("fork, copy on write, wait", r == pid && status == 7 << 8 && shared == 1);
}

static void test_pipe(void) {
  int fd[2]; char buf[8] = {0}; int status;
  sc2(SYS_pipe2, fd, 0);
  long pid = fork_();
  if (pid == 0) { struct timespec64 t = {0, 20000000}; sc4(SYS_clock_nanosleep_time64, 1, 0, &t, 0); sc3(SYS_write, fd[1], "hello", 5); exit_now(0); }
  long r = sc3(SYS_read, fd[0], buf, 8);
  wait_(pid, &status);
  check("pipe between two processes", r == 5 && eq(buf, "hello"));
  sc1(SYS_close, fd[0]); sc1(SYS_close, fd[1]);
}

static void test_signal(void) {
  catch(SIGUSR1, on_signal, 0);
  got_sig = 0; sc2(SYS_kill, sc0(SYS_getpid), SIGUSR1);
  check("signal handler and return", got_sig == SIGUSR1);

  /* A read that a handler interrupts continues with SA_RESTART. */
  int fd[2], status; char c = 0; long me = sc0(SYS_getpid);
  catch(SIGUSR1, on_signal, SA_RESTART);
  got_sig = 0; sc2(SYS_pipe2, fd, 0);
  long pid = fork_();
  if (pid == 0) {
    struct timespec64 t = {0, 30000000};
    sc4(SYS_clock_nanosleep_time64, 1, 0, &t, 0); sc2(SYS_kill, me, SIGUSR1);
    sc4(SYS_clock_nanosleep_time64, 1, 0, &t, 0); sc3(SYS_write, fd[1], "x", 1); exit_now(0);
  }
  long r = sc3(SYS_read, fd[0], &c, 1);
  check("system call restart after a signal", r == 1 && c == 'x' && got_sig == SIGUSR1);
  wait_(pid, &status);
  sc1(SYS_close, fd[0]); sc1(SYS_close, fd[1]);
}

static void test_fault(void) {
  catch(SIGSEGV, on_fault, SA_SIGINFO);
  got_sig = 0; *(volatile int *)0x10 = 1;
  check("SIGSEGV for an unmapped address", got_sig == SIGSEGV && got_addr == (void *)0x10 && got_code == 1);
  got_sig = 0; *(volatile int *)0xC0000000 = 1;
  check("SIGSEGV for kernel memory", got_sig == SIGSEGV && got_addr == (void *)0xC0000000);
  volatile u32 *page = (u32 *)sc6(SYS_mmap2, 0, 8192, 3, 0x22, -1, 0);
  page[0] = 5; page[1024] = 6;
  sc3(SYS_mprotect, page, 4096, 1);
  got_sig = 0; page[0] = 9;
  check("mprotect read-only", got_sig == SIGSEGV && got_code == 2 && page[0] == 5 && page[1024] == 6);
  sc3(SYS_mprotect, page, 4096, 3); page[0] = 10;
  check("mprotect writable again", page[0] == 10);
  long r = sc3(SYS_read, -1, page, 1), e = sc3(SYS_write, 1, (void *)0x10, 4);
  check("EBADF and EFAULT", r == -9 && e == -14);
  sc2(SYS_munmap, page, 8192);
  catch(SIGILL, on_fault, SA_SIGINFO);
  got_sig = 0; __asm__ volatile("SYSCALL 5" : : : "memory");
  int a = got_sig == SIGILL;
  got_sig = 0; __asm__ volatile("MFSR R9, STATUS" : : : "r9", "memory");
  check("SIGILL for a privileged instruction", a && got_sig == SIGILL);
}

static void test_files(void) {
  char buf[8] = {0}; long fd = sc4(SYS_openat, AT_FDCWD, "/test", O_RDWR | O_CREAT, 0600);
  /* The 64-bit offset goes in R5:R6; R4 is unused. */
  long w = sc6(SYS_pwrite64, fd, "abcdef", 6, 0, 0, 4094), r = sc6(SYS_pread64, fd, buf, 3, 0, 0, 4096);
  check("pwrite64 and pread64 at a 64-bit offset", w == 6 && r == 3 && eq(buf, "cde"));
  sc1(SYS_close, fd);
}

static u64 now(void) { struct timespec64 t; sc2(SYS_clock_gettime64, 1, &t); return t.sec * 1000000000ull + t.nsec; }
static void test_time(void) {
  struct timespec64 t = {0, 50000000}; u64 a = now();
  sc4(SYS_clock_nanosleep_time64, 1, 0, &t, 0);
  u64 d = now() - a;
  check("sleep 50 ms", d >= 50000000 && d < 100000000);
}

static void test_preempt(void) {
  /* The child never gives up the CPU by itself. */
  int status; long pid = fork_();
  if (pid == 0) for (;;) __asm__ volatile("" : : : "memory");
  struct timespec64 t = {0, 30000000}; sc4(SYS_clock_nanosleep_time64, 1, 0, &t, 0);
  sc2(SYS_kill, pid, 9); wait_(pid, &status);
  dbg("status", status);
  check("preemption of a busy process", status == 9);
}

static void test_thread(void) {
  /* CLONE_VM | CLONE_SETTLS: the child shares memory and gets its own R30. */
  int status; long *top = (long *)(clone_stack + sizeof clone_stack);
  register long r1 __asm__("r1") = 0x100 | 0x80000 | SIGCHLD;
  register long r2 __asm__("r2") = (long)top; register long r3 __asm__("r3") = 0;
  register long r4 __asm__("r4") = 0x1234; register long r5 __asm__("r5") = 0;
  register long r8 __asm__("r8") = SYS_clone;
  __asm__ volatile("SYSCALL 0\nBNE R1, R0, 1f\nST [%2], R30\nADDI R1, R0, 3\nADDI R8, R0, 93\nSYSCALL 0\n1:"
                   : "+r"(r1), "+r"(r8) : "r"(&clone_value), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
  wait_(r1, &status);
  dbg("val", clone_value); dbg("status", status);
  check("clone with shared memory and TLS", clone_value == 0x1234 && status == 3 << 8);
}

static char *self_argv[] = {"/init", "child", 0}, *self_envp[] = {"HOME=/", 0};
static void test_exec(void) {
  int status; long pid = fork_();
  if (pid == 0) { sc3(SYS_execve, "/init", self_argv, self_envp); exit_now(99); }
  wait_(pid, &status);
  dbg("status", status);
  check("execve with arguments and environment", status == 42 << 8);
}

/* ---- shell ---- */
static void cat(const char *path) {
  static char buf[1024]; long fd = sc4(SYS_openat, AT_FDCWD, path, 0, 0), n;
  if (fd < 0) { put(path); put(": error "); num(-fd); put("\n"); return; }
  flush(); while ((n = sc3(SYS_read, fd, buf, sizeof buf)) > 0) sc3(SYS_write, ofd, buf, n);
  sc1(SYS_close, fd);
}
static void ls(const char *path) {
  static char buf[1024] __attribute__((aligned(8))); long fd = sc4(SYS_openat, AT_FDCWD, path, O_DIRECTORY, 0), n;
  if (fd < 0) { put(path); put(": error "); num(-fd); put("\n"); return; }
  while ((n = sc3(SYS_getdents64, fd, buf, sizeof buf)) > 0)
    for (long at = 0; at < n; at += *(unsigned short *)(buf + at + 16)) { put(buf + at + 19); put(buf[at + 18] == 4 ? "/  " : "  "); }
  put("\n"); sc1(SYS_close, fd);
}
static void uname_(void) {
  static char u[6][65]; sc1(SYS_uname, u);
  for (int i = 0; i < 5; i++) { put(u[i]); put(" "); } put("\n");
}
/* The shell answers on the serial console, and also on the PCG and keyboard
 * (/dev/tty0) when the kernel has them: whichever gets a line is answered. */
static void shell(void) {
  static char line[256]; char *argv[16];
  long tty = sc4(SYS_openat, AT_FDCWD, "/dev/tty0", O_RDWR | O_NOCTTY, 0);
  if (tty < 0) { put("no /dev/tty0: error "); num(-tty); put("\n"); }
  for (;;) {
    long in = 0;
    flush(); ofd = 1; put("# "); flush();
    if (tty >= 0) {
      struct { int fd; short events, revents; } fds[2] = {{0, 1, 0}, {(int)tty, 1, 0}};
      ofd = tty; put("# "); flush();
      while (sc5(SYS_ppoll_time64, fds, 2, 0, 0, 0) <= 0) {}
      in = fds[0].revents ? 0 : tty;
    }
    ofd = in ? in : 1;
    long n = sc3(SYS_read, in, line, sizeof line - 1);
    if (n <= 0) return;
    line[n] = 0; int argc = 0; char *p = line;
    while (argc < 15) { while (*p == ' ' || *p == '\n') *p++ = 0; if (!*p) break; argv[argc++] = p; while (*p && *p != ' ' && *p != '\n') p++; }
    argv[argc] = 0;
    if (!argc) continue;
    if (eq(argv[0], "help")) put("help echo ls cat cd uname test poweroff, or the path of a program\n");
    else if (eq(argv[0], "echo")) { for (int i = 1; i < argc; i++) { put(argv[i]); put(" "); } put("\n"); }
    else if (eq(argv[0], "ls")) ls(argc > 1 ? argv[1] : ".");
    else if (eq(argv[0], "cat")) { for (int i = 1; i < argc; i++) cat(argv[i]); }
    else if (eq(argv[0], "cd")) { if (argc > 1 && sc1(SYS_chdir, argv[1]) < 0) put("cd: error\n"); }
    else if (eq(argv[0], "uname")) uname_();
    else if (eq(argv[0], "poweroff")) return;
    else {
      int status; long pid;
      flush(); pid = fork_();
      if (pid == 0) { long e = sc3(SYS_execve, argv[0], argv, self_envp); put(argv[0]); put(": error "); num(-e); put("\n"); exit_now(127); }
      wait_(pid, &status);
    }
  }
}

__attribute__((noreturn)) void start_c(long *sp) {
  long argc = sp[0]; char **argv = (char **)(sp + 1), **envp = argv + argc + 1;
  if (argc == 2 && eq(argv[1], "child"))
    exit_now(((long)sp & 7) == 0 && envp[0] && eq(envp[0], "HOME=/") ? 42 : 43);
  if (sc0(SYS_getpid) == 1) {
    sc3(SYS_mkdirat, AT_FDCWD, "/proc", 0755); sc3(SYS_mkdirat, AT_FDCWD, "/sys", 0755);
    sc5(SYS_mount, "proc", "/proc", "proc", 0, 0); sc5(SYS_mount, "sysfs", "/sys", "sysfs", 0, 0);
  }
  put("\nuser space is running\n"); uname_(); flush();
  test_registers(); test_fork(); test_pipe(); test_signal(); test_fault(); test_files();
  test_time(); test_preempt(); test_thread(); test_exec();
  put(failed ? "SELF TEST FAILED\n" : "SELF TEST PASSED\n"); flush();
  shell();
  put("power off\n"); flush();
  sc4(SYS_reboot, 0xfee1dead, 672274793, 0x4321fedc, 0);
  exit_now(0);
}
