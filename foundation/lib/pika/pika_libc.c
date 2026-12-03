/* The small libc surface the PikaPython core needs on SRC32.
 *
 * The toolchain already links runtime/string.c (memcpy, memmove, memset,
 * memcmp, strlen) and SoftFloat for arithmetic. This file adds the string,
 * numeric, formatting and math routines the VM and its standard library call,
 * plus the weak-default libc names used by PikaPlatform.c. Everything is
 * freestanding; none of these paths use a host FILE. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include <foundation/fnd.h>

#include "PikaPlatform.h"

int errno;

char *strdup(const char *text) { return pika_platform_strdup(text); }

/* ---- strings ----------------------------------------------------------- */

int strcmp(const char *left, const char *right) {
    while (*left && *left == *right)
        ++left, ++right;
    return (unsigned char)*left - (unsigned char)*right;
}

int strncmp(const char *left, const char *right, size_t count) {
    while (count && *left && *left == *right)
        ++left, ++right, --count;
    return count ? (unsigned char)*left - (unsigned char)*right : 0;
}

char *strcpy(char *out, const char *in) {
    char *start = out;
    while ((*out++ = *in++))
        ;
    return start;
}

char *strncpy(char *out, const char *in, size_t count) {
    char *start = out;
    while (count && *in) {
        *out++ = *in++;
        --count;
    }
    while (count--) {
        *out++ = 0;
    }
    return start;
}

char *strcat(char *out, const char *in) {
    char *end = out;
    while (*end)
        ++end;
    while ((*end++ = *in++))
        ;
    return out;
}

char *strchr(const char *text, int ch) {
    for (;; ++text) {
        if (*text == (char)ch)
            return (char *)text;
        if (!*text)
            return 0;
    }
}

char *strrchr(const char *text, int ch) {
    const char *found = 0;
    for (;; ++text) {
        if (*text == (char)ch)
            found = text;
        if (!*text)
            return (char *)found;
    }
}

char *strstr(const char *text, const char *needle) {
    if (!*needle)
        return (char *)text;
    for (; *text; ++text) {
        const char *a = text, *b = needle;
        while (*a && *b && *a == *b)
            ++a, ++b;
        if (!*b)
            return (char *)text;
    }
    return 0;
}

void *memchr(const void *data, int ch, size_t count) {
    const unsigned char *bytes = data;
    for (size_t i = 0; i < count; ++i)
        if (bytes[i] == (unsigned char)ch)
            return (void *)(bytes + i);
    return 0;
}

/* ---- ctype ------------------------------------------------------------- */

int isdigit(int ch) { return ch >= '0' && ch <= '9'; }
int isspace(int ch) { return ch == ' ' || (ch >= '\t' && ch <= '\r'); }
int isalpha(int ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); }
int isalnum(int ch) { return isalpha(ch) || isdigit(ch); }
int tolower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; }
int toupper(int ch) { return ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch; }
int islower(int ch) { return ch >= 'a' && ch <= 'z'; }
int isupper(int ch) { return ch >= 'A' && ch <= 'Z'; }
int isxdigit(int ch) { return isdigit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'); }
int iscntrl(int ch) { return (ch >= 0 && ch < 32) || ch == 127; }
int isprint(int ch) { return ch >= 32 && ch < 127; }
int isgraph(int ch) { return ch > 32 && ch < 127; }
int isblank(int ch) { return ch == ' ' || ch == '\t'; }
int ispunct(int ch) { return isgraph(ch) && !isalnum(ch); }

/* ---- numbers ----------------------------------------------------------- */

long long strtoll(const char *text, char **end, int base) {
    const char *p = text;
    while (isspace((unsigned char)*p))
        ++p;
    int negative = 0;
    if (*p == '+' || *p == '-')
        negative = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    } else if (base == 0 && p[0] == '0') {
        base = 8;
        ++p;
    } else if (base == 0) {
        base = 10;
    }
    unsigned long long value = 0;
    int any = 0;
    for (;; ++p) {
        int digit;
        if (*p >= '0' && *p <= '9')
            digit = *p - '0';
        else if (*p >= 'a' && *p <= 'z')
            digit = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z')
            digit = *p - 'A' + 10;
        else
            break;
        if (digit >= base)
            break;
        value = value * (unsigned)base + (unsigned)digit;
        any = 1;
    }
    if (end)
        *end = (char *)(any ? p : text);
    return negative ? -(long long)value : (long long)value;
}

long strtol(const char *text, char **end, int base) { return (long)strtoll(text, end, base); }

int atoi(const char *text) { return (int)strtoll(text, 0, 10); }

double strtod(const char *text, char **end) {
    const char *p = text;
    while (isspace((unsigned char)*p))
        ++p;
    int negative = 0;
    if (*p == '+' || *p == '-')
        negative = *p++ == '-';
    double value = 0.0;
    int any = 0;
    while (isdigit((unsigned char)*p)) {
        value = value * 10.0 + (double)(*p++ - '0');
        any = 1;
    }
    if (*p == '.') {
        ++p;
        double scale = 0.1;
        while (isdigit((unsigned char)*p)) {
            value += (double)(*p++ - '0') * scale;
            scale *= 0.1;
            any = 1;
        }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        char *tail = 0;
        long exponent = strtol(p + 1, &tail, 10);
        if (tail != p + 1) {
            p = tail;
            while (exponent > 0) {
                value *= 10.0;
                --exponent;
            }
            while (exponent < 0) {
                value *= 0.1;
                ++exponent;
            }
        }
    }
    if (end)
        *end = (char *)(any ? p : text);
    return negative ? -value : value;
}

/* ---- format ------------------------------------------------------------ */

typedef struct {
    char *out;
    size_t cap;
    size_t len;
} Sink;

static void sink_char(Sink *sink, char ch) {
    if (sink->out && sink->len + 1u < sink->cap)
        sink->out[sink->len] = ch;
    ++sink->len;
}

static void sink_pad(Sink *sink, char ch, int count) {
    while (count-- > 0)
        sink_char(sink, ch);
}

static int digits_unsigned(Sink *sink, unsigned long long value, unsigned base, int upper,
                           int width, int zero, int left, char prefix) {
    char text[32];
    int count = 0;
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        text[count++] = alphabet[value % (unsigned)base];
        value /= (unsigned)base;
    } while (value);
    int total = count + (prefix ? 1 : 0);
    if (!left && !zero)
        sink_pad(sink, ' ', width - total);
    if (prefix)
        sink_char(sink, prefix);
    if (!left && zero)
        sink_pad(sink, '0', width - total);
    while (count)
        sink_char(sink, text[--count]);
    if (left)
        sink_pad(sink, ' ', width - total);
    return total;
}

static int digits_signed(Sink *sink, long long value, int width, int zero, int left, int plus,
                         int space) {
    char prefix = 0;
    unsigned long long magnitude;
    if (value < 0) {
        prefix = '-';
        magnitude = 0ull - (unsigned long long)value;
    } else {
        magnitude = (unsigned long long)value;
        if (plus)
            prefix = '+';
        else if (space)
            prefix = ' ';
    }
    return digits_unsigned(sink, magnitude, 10, 0, width, zero, left, prefix);
}

static int float_text(Sink *sink, double value, int precision, int width, int zero, int left,
                      int plus, int space, char type) {
    char prefix = 0;
    if (value != value) {
        const char *text = "nan";
        int n = 0;
        while (text[n])
            ++n;
        sink_pad(sink, ' ', left ? 0 : width - n);
        while (*text)
            sink_char(sink, *text++);
        sink_pad(sink, ' ', left ? width - n : 0);
        return width > n ? width : n;
    }
    if (value < 0.0) {
        prefix = '-';
        value = -value;
    } else if (plus) {
        prefix = '+';
    } else if (space) {
        prefix = ' ';
    }
    const double limit = 1.0e308;
    if (value > limit) {
        const char *text = "inf";
        int n = 3 + (prefix ? 1 : 0);
        sink_pad(sink, ' ', left ? 0 : width - n);
        if (prefix)
            sink_char(sink, prefix);
        while (*text)
            sink_char(sink, *text++);
        sink_pad(sink, ' ', left ? width - n : 0);
        return width > n ? width : n;
    }
    if (precision < 0)
        precision = 6;
    if (type == 'g' && precision == 0)
        precision = 1;
    if (type == 'g' && value != 0.0) {
        /* %g uses %e outside [1e-4, 1e6); enough for the VM's diagnostics. */
        if (value < 1.0e-4 || value >= 1.0e6)
            type = 'e';
        else
            precision = precision ? precision : 6;
    }
    if (type == 'e' || type == 'E' || type == 'g' || type == 'G') {
        /* The VM prints floats through %f; scientific notation is only used
         * by diagnostics, so normalize here and print the mantissa as fixed. */
        int exponent = 0;
        if (value != 0.0) {
            while (value >= 10.0) {
                value /= 10.0;
                ++exponent;
            }
            while (value < 1.0) {
                value *= 10.0;
                --exponent;
            }
        }
        int written = float_text(sink, value, precision, 0, 0, 1, plus, space, 'f');
        sink_char(sink, type == 'E' || type == 'G' ? 'E' : 'e');
        if (exponent < 0) {
            sink_char(sink, '-');
            exponent = -exponent;
        } else {
            sink_char(sink, '+');
        }
        char digits[8];
        int count = 0;
        do {
            digits[count++] = (char)('0' + exponent % 10);
            exponent /= 10;
        } while (exponent);
        if (count < 2)
            digits[count++] = '0';
        while (count)
            sink_char(sink, digits[--count]);
        return written + 4;
    }
    if (value >= 1.0e19)
        value = 1.0e19 - 1.0;
    unsigned long long scale = 1;
    for (int i = 0; i < precision; ++i)
        scale *= 10;
    unsigned long long whole = (unsigned long long)value;
    double fraction = value - (double)whole;
    unsigned long long part = (unsigned long long)(fraction * (double)scale + 0.5);
    if (part >= scale) {
        part -= scale;
        ++whole;
    }
    char text[32];
    int count = 0;
    do {
        text[count++] = (char)('0' + (char)(whole % 10u));
        whole /= 10u;
    } while (whole);
    int total = count + precision + (precision ? 1 : 0) + (prefix ? 1 : 0);
    if (!left && !zero)
        sink_pad(sink, ' ', width - total);
    if (prefix)
        sink_char(sink, prefix);
    if (!left && zero)
        sink_pad(sink, '0', width - total);
    while (count)
        sink_char(sink, text[--count]);
    if (precision) {
        sink_char(sink, '.');
        for (int i = precision - 1; i >= 0; --i) {
            text[i] = (char)('0' + (char)(part % 10u));
            part /= 10u;
        }
        for (int i = 0; i < precision; ++i)
            sink_char(sink, text[i]);
    }
    if (left)
        sink_pad(sink, ' ', width - total);
    return total;
}

__attribute__((optnone)) static int format(Sink *sink, const char *format, va_list args) {
    for (const char *p = format; *p; ++p) {
        if (*p != '%') {
            sink_char(sink, *p);
            continue;
        }
        ++p;
        int left = 0, plus = 0, space = 0, zero = 0, alternate = 0;
        for (;; ++p) {
            if (*p == '-')
                left = 1;
            else if (*p == '+')
                plus = 1;
            else if (*p == ' ')
                space = 1;
            else if (*p == '0')
                zero = 1;
            else if (*p == '#')
                alternate = 1;
            else
                break;
        }
        int width = 0;
        if (*p == '*') {
            width = va_arg(args, int);
            ++p;
        } else {
            while (isdigit((unsigned char)*p))
                width = width * 10 + (*p++ - '0');
        }
        int precision = -1;
        if (*p == '.') {
            ++p;
            precision = 0;
            if (*p == '*') {
                precision = va_arg(args, int);
                ++p;
            } else {
                while (isdigit((unsigned char)*p))
                    precision = precision * 10 + (*p++ - '0');
            }
        }
        int length = 0;
        if (*p == 'h') {
            length = -1;
            ++p;
            if (*p == 'h')
                ++p;
        } else if (*p == 'l') {
            length = 1;
            ++p;
            if (*p == 'l') {
                length = 2;
                ++p;
            }
        } else if (*p == 'z' || *p == 't') {
            length = 3;
            ++p;
        } else if (*p == 'j') {
            length = 2;
            ++p;
        }
        char type = *p;
        if (!type)
            break;
        if (type == '%') {
            sink_char(sink, '%');
            continue;
        }
        if (type == 'c') {
            char ch = (char)va_arg(args, int);
            if (!left)
                sink_pad(sink, ' ', width - 1);
            sink_char(sink, ch);
            if (left)
                sink_pad(sink, ' ', width - 1);
            continue;
        }
        if (type == 's') {
            const char *text = va_arg(args, const char *);
            if (!text)
                text = "(null)";
            int count = 0;
            while (text[count] && (precision < 0 || count < precision))
                ++count;
            if (!left)
                sink_pad(sink, ' ', width - count);
            for (int i = 0; i < count; ++i)
                sink_char(sink, text[i]);
            if (left)
                sink_pad(sink, ' ', width - count);
            continue;
        }
        if (type == 'p') {
            unsigned long long value = (uintptr_t)va_arg(args, void *);
            digits_unsigned(sink, value, 16, 0, width, zero, left, 'x');
            continue;
        }
        if (type == 'f' || type == 'F' || type == 'e' || type == 'E' || type == 'g' ||
            type == 'G') {
            double value = va_arg(args, double);
            float_text(sink, value, precision, width, zero, left, plus, space, type);
            continue;
        }
        if (type == 'd' || type == 'i') {
            long long value;
            if (length == 2)
                value = va_arg(args, long long);
            else if (length == 1)
                value = va_arg(args, long);
            else
                value = va_arg(args, int);
            digits_signed(sink, value, width, zero, left, plus, space);
            continue;
        }
        if (type == 'u' || type == 'x' || type == 'X' || type == 'o') {
            unsigned long long value;
            if (length == 2)
                value = va_arg(args, unsigned long long);
            else if (length == 1)
                value = va_arg(args, unsigned long);
            else
                value = va_arg(args, unsigned);
            char prefix = 0;
            if (alternate && type == 'x' && value)
                prefix = 'x';
            else if (alternate && type == 'X' && value)
                prefix = 'X';
            digits_unsigned(sink, value, type == 'o' ? 8 : (type == 'u' ? 10 : 16),
                            type == 'X', width, zero, left, prefix);
            continue;
        }
        sink_char(sink, '%');
        sink_char(sink, type);
    }
    return (int)sink->len;
}

__attribute__((optnone)) int vsnprintf(char *out, size_t size, const char *format_text, va_list args) {
    Sink sink = {out, size, 0};
    if (out && size)
        out[0] = 0;
    int result = format(&sink, format_text, args);
    if (out && size)
        out[sink.len < size ? sink.len : size - 1u] = 0;
    return result;
}

int snprintf(char *out, size_t size, const char *format_text, ...) {
    va_list args;
    va_start(args, format_text);
    int result = vsnprintf(out, size, format_text, args);
    va_end(args);
    return result;
}

int sprintf(char *out, const char *format_text, ...) {
    va_list args;
    va_start(args, format_text);
    int result = vsnprintf(out, 0x7FFFFFFFu, format_text, args);
    va_end(args);
    return result;
}

int vprintf(const char *format_text, va_list args) {
    char buffer[512];
    int needed = vsnprintf(buffer, sizeof buffer, format_text, args);
    if (needed < 0)
        return needed;
    if ((size_t)needed < sizeof buffer) {
        for (int i = 0; i < needed; ++i)
            pika_platform_putchar(buffer[i]);
        return needed;
    }
    char *full = pika_platform_malloc((size_t)needed + 1u);
    if (!full)
        return -1;
    va_list copy;
    va_copy(copy, args);
    vsnprintf(full, (size_t)needed + 1u, format_text, copy);
    va_end(copy);
    for (int i = 0; i < needed; ++i)
        pika_platform_putchar(full[i]);
    pika_platform_free(full);
    return needed;
}

int printf(const char *format_text, ...) {
    va_list args;
    va_start(args, format_text);
    int result = vprintf(format_text, args);
    va_end(args);
    return result;
}

int putchar(int ch) { return pika_platform_putchar((char)ch); }
int fflush(FILE *stream) {
    (void)stream;
    return 0;
}

/* ---- process ----------------------------------------------------------- */

void exit(int code) {
    fnd_exit(code);
    for (;;)
        ;
}

void abort(void) { exit(134); }

/* ---- qsort (small arrays; the VM only sorts shells and exception tables) - */

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *)) {
    unsigned char *items = base;
    for (size_t i = 1; i < count; ++i) {
        for (size_t j = i; j > 0; --j) {
            unsigned char *a = items + (j - 1u) * size;
            unsigned char *b = items + j * size;
            if (compare(a, b) <= 0)
                break;
            for (size_t k = 0; k < size; ++k) {
                unsigned char tmp = a[k];
                a[k] = b[k];
                b[k] = tmp;
            }
        }
    }
}

/* ---- math (SoftFloat-backed) ------------------------------------------ */

double fabs(double value) { return value < 0.0 ? -value : value; }

double floor(double value) {
    if (value >= 0.0) {
        unsigned long long whole = (unsigned long long)value;
        return (double)whole;
    }
    unsigned long long whole = (unsigned long long)(-value);
    return -(double)whole - ((double)whole != -value);
}

double ceil(double value) { return -floor(-value); }

double fmod(double value, double divisor) {
    if (divisor == 0.0)
        return 0.0;
    double quotient = value / divisor;
    if (quotient < 0.0)
        quotient = -floor(-quotient);
    else
        quotient = floor(quotient);
    return value - quotient * divisor;
}

double sqrt(double value) {
    if (value <= 0.0)
        return 0.0;
    double guess = value > 1.0 ? value : 1.0;
    for (int i = 0; i < 24; ++i)
        guess = 0.5 * (guess + value / guess);
    return guess;
}

double pow(double base, double exponent) {
    if (exponent == 0.0)
        return 1.0;
    long long power = (long long)exponent;
    if ((double)power != exponent) {
        /* Fractional powers are rare in scripts; use exp(exponent*log(base))
         * is not available, so keep a conservative square-root chain. */
        double result = 1.0;
        double fraction = exponent;
        int negative = fraction < 0.0;
        if (negative)
            fraction = -fraction;
        while (fraction >= 1.0) {
            result *= base;
            fraction -= 1.0;
        }
        if (fraction > 0.0)
            result *= sqrt(base);
        return negative ? 1.0 / result : result;
    }
    int negative = power < 0;
    if (negative)
        power = -power;
    double result = 1.0;
    while (power) {
        if (power & 1)
            result *= base;
        base *= base;
        power >>= 1;
    }
    return negative ? 1.0 / result : result;
}
