/* /dev/ptmx and /dev/pty<n> (doc/spec_Foundation_API.md §9.10), from one process: master and slave calls
 * are synchronous, so each step only reads what is already there. Exit code = the failing line, else 0. */
#include <foundation/fnd.h>
#include <foundation/sys.h>
#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)

static fnd_handle master, slave;
static uint32_t index_of;

static void open_pair(void) {
    char path[16] = "/dev/pty0";
    fnd_msg rep;
    CHECK(fnd_file_open("/dev/ptmx", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &master) == FND_OK);
    CHECK(fnd_call(master, FND_PTY_GET_INFO, 0, 0, 0, 0, 0, &rep) == FND_OK);
    index_of = rep.a0;
    CHECK(index_of < FND_PTY_COUNT);
    path[8] = (char)('0' + index_of);
    CHECK(fnd_file_open(path, FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &slave) == FND_OK);
}

static void put(fnd_handle h, const char *s) {
    uint32_t n = 0, got;
    while (s[n]) ++n;
    CHECK(fnd_write(h, s, n, &got) == FND_OK && got == n);
}

/* The master reads exactly s (the bytes are already queued). */
#define expect(s) expect_at(s, __LINE__)
static void expect_at(const char *s, int line) {
    char buf[64];
    uint32_t n = 0, got;
    while (s[n]) ++n;
    if (!(fnd_read(master, buf, sizeof buf, &got) == FND_OK && got == n)) fnd_exit(line);
    for (uint32_t i = 0; i < n; ++i) if (buf[i] != s[i]) fnd_exit(line);
}

static void mode(uint32_t m) {
    uint32_t args[4] = {m, 0, 0, 0};
    CHECK(fnd_call(slave, FND_CON_SET_MODE, args, 0, 0, 0, 0, 0) == FND_OK);
}

static void key(uint32_t code, uint32_t ch, uint32_t mods) {
    uint32_t args[4] = {FND_CON_NOWAIT, 0, 0, 0};
    fnd_msg rep;
    CHECK(fnd_call(slave, FND_CON_READ_KEY, args, 0, 0, 0, 0, &rep) == FND_OK);
    CHECK(rep.a0 == code && rep.a1 == ch && rep.a2 == mods);
}

static void no_key(void) {
    uint32_t args[4] = {FND_CON_NOWAIT, 0, 0, 0};
    fnd_msg rep;
    CHECK(fnd_call(slave, FND_CON_READ_KEY, args, 0, 0, 0, 0, &rep) == FND_END);
}

static void line_and_echo(void) {
    char buf[32];
    uint32_t got;
    fnd_stat_t st;
    CHECK(fnd_stream_stat(slave, &st) == FND_OK && st.type == FND_TYPE_CONSOLE);
    /* LINE mode: the line is edited with the echo going to the master (LF is CR LF). */
    put(master, "abx\x7f" "c\r");
    CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK && got == 4);
    CHECK(buf[0] == 'a' && buf[1] == 'b' && buf[2] == 'c' && buf[3] == '\n');
    expect("abx\b \bc\r\n");
    /* Ctrl+C without a break waiter drops the line; Ctrl+D on an empty line is EOF. */
    put(master, "zzz\x03" "ok\r");
    CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK && got == 3 && buf[0] == 'o' && buf[2] == '\n');
    put(master, "\x04");
    CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK && got == 0);
    for (uint32_t i = 0; i < 64; ++i) { char t[32]; if (fnd_read(master, t, sizeof t, &got) != FND_OK || got < sizeof t) break; }
}

static void output_and_flags(void) {
    fnd_msg rep;
    uint32_t args[4] = {0, 0, 0, 0};
    /* The slave's output reaches the master; ONLCR doubles LF once, not after a CR. */
    put(slave, "hi\nyo\r\n");
    expect("hi\r\nyo\r\n");
    args[0] = 0;
    CHECK(fnd_call(master, FND_PTY_SET_FLAGS, args, 0, 0, 0, 0, &rep) == FND_OK && rep.a0 == FND_PTY_F_ONLCR);
    put(slave, "a\n");
    expect("a\n");
    args[0] = FND_PTY_F_ONLCR;
    CHECK(fnd_call(master, FND_PTY_SET_FLAGS, args, 0, 0, 0, 0, 0) == FND_OK);
    args[0] = 2;
    CHECK(fnd_call(master, FND_PTY_SET_FLAGS, args, 0, 0, 0, 0, 0) == FND_E_BAD_ARG);
    /* CON_* output operations become ANSI. */
    CHECK(fnd_call(slave, FND_CON_CLEAR, 0, 0, 0, 0, 0, 0) == FND_OK);
    expect("\033[2J\033[H");
    args[0] = 4; args[1] = 2;
    CHECK(fnd_call(slave, FND_CON_SET_CURSOR, args, 0, 0, 0, 0, 0) == FND_OK);
    expect("\033[3;5H");
    args[0] = 1; args[1] = 12;
    CHECK(fnd_call(slave, FND_CON_SET_COLOR, args, 0, 0, 0, 0, 0) == FND_OK);
    expect("[0;31;104m");
    /* Size. */
    CHECK(fnd_call(slave, FND_CON_GET_SIZE, 0, 0, 0, 0, 0, &rep) == FND_OK && rep.a0 == 80 && rep.a1 == 24);
    args[0] = 100; args[1] = 40;
    CHECK(fnd_call(master, FND_PTY_SET_SIZE, args, 0, 0, 0, 0, 0) == FND_OK);
    CHECK(fnd_call(slave, FND_CON_GET_SIZE, 0, 0, 0, 0, 0, &rep) == FND_OK && rep.a0 == 100 && rep.a1 == 40);
    CHECK(fnd_call(master, FND_PTY_GET_SIZE, 0, 0, 0, 0, 0, &rep) == FND_OK && rep.a0 == 100 && rep.a1 == 40);
    args[0] = 0;
    CHECK(fnd_call(master, FND_PTY_SET_SIZE, args, 0, 0, 0, 0, 0) == FND_E_BAD_ARG);
    args[0] = 100; args[1] = 40;
    CHECK(fnd_call(slave, FND_PTY_SET_SIZE, args, 0, 0, 0, 0, 0) == FND_E_UNSUPPORTED); /* master only */
    CHECK(fnd_call(slave, FND_CON_GET_CURSOR, 0, 0, 0, 0, 0, 0) == FND_E_UNSUPPORTED);
}

static void raw_and_keys(void) {
    char buf[8];
    uint32_t got;
    mode(FND_CON_RAW);
    /* RAW: characters come back as UTF-8 with no echo; other keys only through CON_READ_KEY. */
    put(master, "x\xe6\x97\xa5");
    CHECK(fnd_read(slave, buf, 1, &got) == FND_OK && got == 1 && buf[0] == 'x');
    CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK && got == 3 && (uint8_t)buf[0] == 0xe6);
    put(master, "\033[A\033[1;5C\033[3~\033[5~\033[Z\033[99;9~\033Oa\x01\t\177");
    key(FND_KEY_UP, 0, 0);
    key(FND_KEY_RIGHT, 0, FND_MOD_CTRL);
    key(FND_KEY_DELETE, 0, 0);
    key(FND_KEY_PAGE_UP, 0, 0);
    key(FND_KEY_TAB, 0, FND_MOD_SHIFT);
    key(FND_KEY_CHAR, 'a', FND_MOD_CTRL); /* ESC [ 99 ; 9 ~ and ESC O a are consumed without a key */
    key(FND_KEY_TAB, 0, 0);
    key(FND_KEY_BACKSPACE, 0, 0);
    no_key();
    put(master, "\033x");
    key(FND_KEY_CHAR, 'x', FND_MOD_ALT);
    /* A lone ESC is a key once nothing follows it for 5 ticks. */
    put(master, "\033");
    no_key();
    fnd_sys_sleep(10);
    key(FND_KEY_ESC, 0, 0);
    no_key();
    mode(FND_CON_LINE);
}

static void drain_master(void) {
    char buf[64];
    uint32_t got;
    for (;;) {
        /* Only what is queued: stop when a read returns less than asked (it never waits if data is there). */
        CHECK(fnd_read(master, buf, sizeof buf, &got) == FND_OK);
        if (got < sizeof buf)
            return;
    }
}

/* A read that waits, and a write that waits for room (another process does the other side). */
static void blocking(void) {
    char buf[64];
    uint32_t got, n;
    static char big[4096];
    for (uint32_t i = 0; i < sizeof big; ++i) big[i] = 'A';
    int32_t child = fnd_proc_fork();
    if (child == FND_E_UNSUPPORTED) /* nommu: no fork, so no second process to wait on */
        return;
    CHECK(child >= 0);
    if (child == 0) {
        CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK); /* waits for the master's line */
        fnd_exit((int32_t)got);
    }
    fnd_sys_sleep(5);
    put(master, "hey\r");
    int32_t code = -1;
    CHECK(fnd_proc_wait((fnd_handle)child, &code) == FND_OK && code == 4);
    fnd_close((fnd_handle)child);
    drain_master();
    /* Fill the ring (8192 bytes); the next write of the slave waits until the master reads. */
    CHECK(fnd_write(slave, big, sizeof big, &n) == FND_OK && n == sizeof big);
    CHECK(fnd_write(slave, big, sizeof big, &n) == FND_OK && n == sizeof big);
    child = fnd_proc_fork();
    CHECK(child >= 0);
    if (child == 0) {
        CHECK(fnd_write(slave, "TAIL", 4, &n) == FND_OK && n == 4);
        fnd_exit(7);
    }
    fnd_sys_sleep(5);
    CHECK(fnd_read(master, big, sizeof big, &got) == FND_OK && got == sizeof big);
    code = -1;
    CHECK(fnd_proc_wait((fnd_handle)child, &code) == FND_OK && code == 7);
    fnd_close((fnd_handle)child);
    CHECK(fnd_read(master, big, sizeof big, &got) == FND_OK && got == sizeof big);
    expect("TAIL");
    /* A master read that waits for the slave's output. */
    child = fnd_proc_fork();
    CHECK(child >= 0);
    if (child == 0) {
        fnd_sys_sleep(5);
        put(slave, "late");
        fnd_exit(0);
    }
    expect("late");
    CHECK(fnd_proc_wait((fnd_handle)child, &code) == FND_OK && code == 0);
    fnd_close((fnd_handle)child);
}

/* A program whose standard streams and console are the slave. */
static void run_child(void) {
    static const char *const argv[] = {"/bin/echo.wax", "hello", "pty"};
    fnd_exec_t ex = {3u, argv, "/", slave, slave, slave, FND_EXEC_CONSOLE_STDIN, 0};
    fnd_handle child;
    int32_t code = -1;
    CHECK(fnd_proc_exec(argv[0], &ex, &child) == FND_OK);
    CHECK(fnd_proc_wait(child, &code) == FND_OK && code == 0);
    fnd_close(child);
    expect("hello pty\r\n");
}

static void hangup_and_reuse(void) {
    char buf[8];
    uint32_t got, first = index_of;
    fnd_msg rep;
    CHECK(fnd_close(master) == FND_OK);
    CHECK(fnd_read(slave, buf, sizeof buf, &got) == FND_OK && got == 0); /* hangup: EOF */
    CHECK(fnd_write(slave, "x", 1, &got) == FND_E_PEER_GONE);
    CHECK(fnd_call(slave, FND_CON_BREAK_WAIT, 0, 0, 0, 0, 0, &rep) == FND_E_PEER_GONE);
    CHECK(fnd_close(slave) == FND_OK);
    char path[16] = "/dev/pty0";
    path[8] = (char)('0' + first);
    fnd_handle h;
    CHECK(fnd_file_open(path, FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_E_NO_MEDIA); /* freed */
    /* The slave side closes: the master reads what is left, then EOF. */
    open_pair();
    CHECK(index_of == first); /* the first free pair */
    put(slave, "x");
    CHECK(fnd_close(slave) == FND_OK);
    expect("x");
    CHECK(fnd_read(master, buf, sizeof buf, &got) == FND_OK && got == 0);
    CHECK(fnd_close(master) == FND_OK);
}

static void limits(void) {
    fnd_handle m[FND_PTY_COUNT + 1u], h;
    for (uint32_t i = 0; i < FND_PTY_COUNT; ++i)
        CHECK(fnd_file_open("/dev/ptmx", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &m[i]) == FND_OK);
    CHECK(fnd_file_open("/dev/ptmx", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_E_LIMIT);
    for (uint32_t i = 0; i < FND_PTY_COUNT; ++i)
        CHECK(fnd_close(m[i]) == FND_OK);
    CHECK(fnd_file_open("/dev/ptmx", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_close(h) == FND_OK);
}

int main(void) {
    fnd_init();
    fnd_handle h;
    CHECK(fnd_file_open("/dev/pty0", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_E_NO_MEDIA);
    open_pair();
    line_and_echo();
    output_and_flags();
    raw_and_keys();
    blocking();
    run_child();
    hangup_and_reuse();
    limits();
    const char *done = "pty guest passed\n";
    uint32_t n = 0;
    while (done[n]) ++n;
    CHECK(fnd_write(fnd_std_out(), done, n, 0) == FND_OK);
    return 0;
}
