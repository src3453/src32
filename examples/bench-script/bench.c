/* /bin/bench: runs every "<interpreter> <script>" line of /bench/list.txt as a
 * child process whose stdout is /bench/out.txt, and appends
 * "T <script> <ticks> <exit code>" (kernel ticks, 10 ms) after each one.
 * The time includes loading the interpreter and compiling the script; run.py
 * subtracts an empty script. */
#include <foundation/fnd.h>
#include <foundation/sys.h>

static char list[2048];

static void put(fnd_handle h, const char *s) {
    uint32_t n = 0, done = 0;
    while (s[n])
        ++n;
    while (done < n) {
        uint32_t got = 0;
        if (fnd_write(h, s + done, n - done, &got) < 0 || !got)
            return;
        done += got;
    }
}

static void put_dec(fnd_handle h, int32_t value) {
    char text[13];
    uint32_t v = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
    int i = 12;
    text[i] = 0;
    do {
        text[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    if (value < 0)
        text[--i] = '-';
    put(h, text + i);
}

int main(void) {
    fnd_init();
    fnd_handle in = 0, out = 0;
    if (fnd_file_open("/bench/list.txt", FND_OPEN_READ, 0, &in) < 0)
        fnd_exit(1);
    uint32_t used = 0, got = 0;
    while (used < sizeof list - 1 && fnd_read(in, list + used, sizeof list - 1 - used, &got) >= 0 && got)
        used += got;
    list[used] = 0;
    fnd_close(in);
    if (fnd_file_open("/bench/out.txt", FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC,
                      FND_MODE_DEFAULT, &out) < 0)
        fnd_exit(2);
    char *p = list;
    while (*p) {
        const char *argv[2];
        argv[0] = p;
        while (*p && *p != ' ')
            ++p;
        if (!*p)
            break;
        *p++ = 0;
        argv[1] = p;
        while (*p && *p != '\n')
            ++p;
        if (*p)
            *p++ = 0;
        fnd_exec_t ex = {0};
        ex.argc = 2;
        ex.argv = argv;
        ex.std_out = out;
        fnd_handle proc = 0;
        int32_t code = 0;
        uint32_t start = (uint32_t)fnd_sys_time_get(0);
        fnd_status status = fnd_proc_exec(argv[0], &ex, &proc);
        if (status >= 0) {
            fnd_proc_wait(proc, &code);
            fnd_close(proc);
        } else {
            code = status;
        }
        uint32_t ticks = (uint32_t)fnd_sys_time_get(0) - start;
        put(out, "T ");
        put(out, argv[1]);
        put(out, " ");
        put_dec(out, (int32_t)ticks);
        put(out, " ");
        put_dec(out, code);
        put(out, "\n");
        fnd_sync(out);
        put(fnd_std_out(), argv[1]);
        put(fnd_std_out(), "\n");
    }
    put(out, "DONE\n");
    fnd_sync(out);
    fnd_close(out);
    fnd_exit(0);
}
