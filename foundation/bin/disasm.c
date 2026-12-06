/* disasm [-a] [-r] [-b BASE] [-o OUTPUT] FILE: SRC32 disassembler
 * (doc/spec_Foundation_cc.md). WAX v2 and v4 files are recognised; other
 * files, or any file with -r, are raw instructions at BASE. */
#include "cmd.h"
#include "disasm_core.h"

#define USAGE "disasm [-a] [-r] [-b BASE] [-o OUTPUT] FILE"
#define MAX_FILE 0x00200000u

static char output[FND_IPC_MAX_DATA];
static uint32_t output_len;
static fnd_handle output_handle;
static fnd_status output_status;

static void flush(void) {
    if (output_len && output_status == FND_OK)
        output_status = fnd_write(output_handle, output, output_len, 0);
    output_len = 0;
}

static void dis_puts(const char *text) {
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

static fnd_status load(const char *path, uint8_t **data, uint32_t *size) {
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status != FND_OK)
        return status;
    if (st.size_hi || st.size_lo > MAX_FILE)
        return FND_E_LIMIT;
    uint8_t *bytes = fnd_mem_alloc(st.size_lo + 1u);
    if (!bytes)
        return FND_E_NO_MEMORY;
    fnd_handle h;
    status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    if (status != FND_OK)
        return status;
    status = fnd_read(h, bytes, st.size_lo, size);
    fnd_close(h);
    *data = bytes;
    return status;
}

static int run(uint32_t argc) {
    const char *input = 0, *target = 0;
    uint32_t base = 0;
    int show_address = 0, raw = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *arg = fnd_argv(i);
        if (same(arg, "-a"))
            show_address = 1;
        else if (same(arg, "-r"))
            raw = 1;
        else if (same(arg, "-b") && i + 1 < argc && number(fnd_argv(i + 1), &base))
            raw = 1, ++i;
        else if (same(arg, "-o") && i + 1 < argc)
            target = fnd_argv(++i);
        else if (arg[0] != '-' && !input)
            input = arg;
        else
            return cmd_usage(USAGE);
    }
    if (!input)
        return cmd_usage(USAGE);

    uint8_t *file;
    uint32_t size;
    fnd_status status = load(input, &file, &size);
    if (status != FND_OK)
        return cmd_report("disasm", input, status);
    uint8_t *marks = fnd_mem_alloc(size + 1u);
    if (!marks)
        return cmd_report("disasm", input, FND_E_NO_MEMORY);

    output_handle = fnd_std_out();
    if (target) {
        status = fnd_file_open(target, FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC, FND_MODE_DEFAULT,
                               &output_handle);
        if (status != FND_OK)
            return cmd_report("disasm", target, status);
    }

    int bad = 0;
    if (!raw && dis_is_wax(file, size)) {
        uint32_t version = (uint32_t)file[4] << 8 | file[5];
        bad = version == 2u ? dis_wax2(file, size, marks, show_address)
              : version == 4u ? dis_wax4(file, size, marks, show_address) : -3;
    } else {
        if (base)
            dis_directive(".ORG", base, 0, 0);
        dis_code(file, size, base, marks, show_address);
    }
    flush();
    if (target)
        fnd_close(output_handle);
    if (bad) {
        cmd_err(bad == -2 ? "disasm: compressed WAX v4 segments are not supported\n"
                : bad == -3 ? "disasm: unsupported WAX version (use -r for raw bytes)\n"
                            : "disasm: malformed WAX file\n");
        return FND_E_FORMAT;
    }
    return output_status == FND_OK ? 0 : cmd_report("disasm", target, output_status);
}

CMD_MAIN(run)
