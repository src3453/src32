/* Canonical hex dump writer shared by /bin/hexdump and waxinfo -x.
 *
 * One line per 16 bytes: "ADDRESS  xx xx ... xx  xx ... xx  |text|", the
 * address in 8 hex digits. A short last line is padded so the text column
 * stays aligned. The includer provides hd_puts(). */
#ifndef SRC32_HEXDUMP_CORE_H
#define SRC32_HEXDUMP_CORE_H
#include <stdint.h>

static void hd_puts(const char *text);

/* Writes size bytes at data as lines for addresses starting at address. Call
 * with size a multiple of 16 for every chunk but the last, so that lines stay
 * whole. */
static void hd_dump(const uint8_t *data, uint32_t size, uint32_t address) {
    static const char digits[] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < size; i += 16u) {
        char line[80];
        uint32_t n = 0, count = size - i < 16u ? size - i : 16u;
        for (int k = 7; k >= 0; --k)
            line[n++] = digits[((address + i) >> (4 * k)) & 15u];
        line[n++] = ' ';
        for (uint32_t k = 0; k < 16u; ++k) {
            if (k == 8u)
                line[n++] = ' ';
            line[n++] = ' ';
            if (k < count) {
                line[n++] = digits[data[i + k] >> 4];
                line[n++] = digits[data[i + k] & 15u];
            } else {
                line[n++] = ' ';
                line[n++] = ' ';
            }
        }
        line[n++] = ' ';
        line[n++] = ' ';
        line[n++] = '|';
        for (uint32_t k = 0; k < count; ++k)
            line[n++] = data[i + k] >= 32u && data[i + k] <= 126u ? (char)data[i + k] : '.';
        line[n++] = '|';
        line[n++] = '\n';
        line[n] = 0;
        hd_puts(line);
    }
}

#endif
