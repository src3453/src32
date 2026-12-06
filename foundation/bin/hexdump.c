/* hexdump [-s OFFSET] [-n LENGTH] FILE...: canonical hex dump of files to
 * STDOUT (doc/spec_Foundation_shell.md section 10.3). Unlike `hex` it does not
 * edit, has no size limit (the file is read in chunks) and can be redirected.
 * A file named "-" is STDIN. */
#include "cmd.h"
#include "hexdump_core.h"

#define USAGE "hexdump [-s OFFSET] [-n LENGTH] FILE..."

static char output[FND_IPC_MAX_DATA];
static uint32_t output_len;
static fnd_status output_status;

static void flush(void) {
    if (output_len && output_status == FND_OK)
        output_status = fnd_write(fnd_std_out(), output, output_len, 0);
    output_len = 0;
}

static void hd_puts(const char *text) {
    while (*text) {
        if (output_len == sizeof output)
            flush();
        output[output_len++] = *text++;
    }
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

/* A 32-bit number, decimal or 0x hexadecimal. */
static int number(const char *s, uint32_t *out) {
    uint32_t value = 0, radix = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        radix = 16, s += 2;
    if (!*s)
        return 0;
    for (; *s; ++s) {
        uint32_t digit = *s >= '0' && *s <= '9' ? (uint32_t)(*s - '0')
                         : *s >= 'a' && *s <= 'f' ? (uint32_t)(*s - 'a' + 10)
                         : *s >= 'A' && *s <= 'F' ? (uint32_t)(*s - 'A' + 10) : 16u;
        if (digit >= radix || value > (0xFFFFFFFFu - digit) / radix)
            return 0;
        value = value * radix + digit;
    }
    *out = value;
    return 1;
}

static uint8_t chunk[4096];

/* The tail line holds the end address, like hexdump -C. */
static void out_end(uint32_t address) {
    char text[10];
    for (int k = 7; k >= 0; --k)
        text[7 - k] = "0123456789ABCDEF"[(address >> (4 * k)) & 15u];
    text[8] = '\n';
    text[9] = 0;
    hd_puts(text);
}

/* Skips `skip` bytes, then dumps up to `limit` bytes of the stream. */
static fnd_status dump(fnd_handle h, uint32_t skip, uint32_t limit, int has_limit) {
    fnd_status status = FND_OK;
    uint32_t address = skip, pending = 0;
    for (uint32_t discarded = 0; discarded < skip;) {
        uint32_t want = skip - discarded < sizeof chunk ? skip - discarded : sizeof chunk, got = 0;
        status = fnd_read(h, chunk, want, &got);
        if (status != FND_OK || got == 0)
            return status;
        discarded += got;
    }
    for (;;) {
        uint32_t want = (uint32_t)sizeof chunk - pending, got = 0;
        if (has_limit && want > limit)
            want = limit;
        if (!want)
            break;
        status = fnd_read(h, chunk + pending, want, &got);
        if (status != FND_OK || got == 0)
            break;
        if (has_limit)
            limit -= got;
        got += pending;
        /* Whole lines now; the odd bytes wait for the next read. */
        uint32_t whole = got & ~15u;
        hd_dump(chunk, whole, address);
        address += whole;
        pending = got - whole;
        for (uint32_t i = 0; i < pending; ++i)
            chunk[i] = chunk[whole + i];
    }
    if (pending) {
        hd_dump(chunk, pending, address);
        address += pending;
    }
    if (address != skip || pending)
        out_end(address);
    return status;
}

static int run(uint32_t argc) {
    uint32_t skip = 0, limit = 0, first = 1;
    int has_limit = 0;
    for (; first < argc; ++first) {
        const char *arg = fnd_argv(first);
        if (arg[0] != '-' || !arg[1])
            break;
        if (same(arg, "--")) {
            ++first;
            break;
        }
        if (same(arg, "-s") && first + 1 < argc && number(fnd_argv(first + 1), &skip))
            ++first;
        else if (same(arg, "-n") && first + 1 < argc && number(fnd_argv(first + 1), &limit))
            has_limit = 1, ++first;
        else
            return cmd_usage(USAGE);
    }
    if (first >= argc)
        return cmd_usage(USAGE);

    int32_t result = FND_OK;
    for (uint32_t i = first; i < argc && output_status == FND_OK; ++i) {
        const char *path = fnd_argv(i);
        fnd_handle h;
        fnd_status status = FND_OK;
        if (same(path, "-")) {
            h = fnd_std_in();
        } else {
            fnd_stat_t st;
            status = fnd_path_stat(path, &st);
            if (status == FND_OK && st.type == FND_TYPE_DIR)
                status = FND_E_IS_DIR;
            if (status == FND_OK)
                status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
        }
        if (status == FND_OK) {
            if (first + 1 < argc) {
                hd_puts(i > first ? "\n" : "");
                hd_puts(path);
                hd_puts(":\n");
            }
            status = dump(h, skip, limit, has_limit);
            if (h != fnd_std_in())
                fnd_close(h);
        }
        if (status != FND_OK) {
            flush();
            int32_t code = cmd_report("hexdump", path, status);
            if (result == FND_OK)
                result = code;
        }
    }
    flush();
    if (output_status != FND_OK && result == FND_OK)
        result = cmd_report("hexdump", 0, output_status);
    return result;
}

CMD_MAIN(run)
