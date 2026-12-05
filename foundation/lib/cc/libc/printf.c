/* The printf family: flags - 0 + space #, width and precision (also *),
 * lengths hh h l ll z t j L, conversions d i u o x X c s p % f F e E g G.
 * Floating point output shows at most 17 significant decimals. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void __cc_stream_put(FILE *f, int c);
void __cc_stream_done(FILE *f);

struct sink {
    FILE *file;
    char *text;
    size_t capacity;
    size_t length;
};

static void emit(struct sink *s, int c) {
    if (s->file)
        __cc_stream_put(s->file, c);
    else if (s->length + 1 < s->capacity)
        s->text[s->length] = c;
    ++s->length;
}

#define LEFT 1
#define ZERO 2
#define PLUS 4
#define SPACE 8
#define ALTERNATE 16

/* prefix (sign or 0x), zeros, body, padded to width. */
static void field(struct sink *s, const char *prefix, const char *body, int length, int zeros, int width,
                  int flags) {
    int total = (int)strlen(prefix) + zeros + length;
    if ((flags & ZERO) && !(flags & LEFT) && width > total) {
        zeros += width - total;
        total = width;
    }
    if (!(flags & LEFT))
        for (; total < width; ++total)
            emit(s, ' ');
    while (*prefix)
        emit(s, *prefix++);
    while (zeros--)
        emit(s, '0');
    for (int i = 0; i < length; ++i)
        emit(s, body[i]);
    for (; total < width; ++total)
        emit(s, ' ');
}

/* Writes the digits of v so that they end at `end`; 0 has none. */
static int digits_of(char *end, unsigned long long v, unsigned base, const char *table) {
    int n = 0;
    /* 32-bit division where it is enough: the 64-bit helper is slow. */
    while (v > 0xFFFFFFFFull) {
        *--end = table[v % base];
        v /= base;
        ++n;
    }
    unsigned w = v;
    while (w) {
        *--end = table[w % base];
        w /= base;
        ++n;
    }
    return n;
}

static const char *sign_of(int negative, int flags) {
    return negative ? "-" : flags & PLUS ? "+" : flags & SPACE ? " " : "";
}

static double power_of_ten(int n) {
    double r = 1.0, square = 10.0;
    for (; n; n >>= 1, square *= square)
        if (n & 1)
            r *= square;
    return r;
}

/* v >= 0 with `precision` decimals into out; returns the length. */
static int fixed(char *out, double v, int precision, int alternate) {
    int shown = precision > 17 ? 17 : precision;
    unsigned long long whole = (unsigned long long)v;
    double scale = power_of_ten(shown);
    double rest = (v - (double)whole) * scale;
    unsigned long long fraction = (unsigned long long)rest;
    double left = rest - (double)fraction;
    if (left > 0.5 || (left == 0.5 && ((shown ? fraction : whole) & 1)))
        ++fraction;
    if ((double)fraction >= scale) {
        fraction = 0;
        ++whole;
    }
    char tmp[24];
    int n = digits_of(tmp + sizeof tmp, whole, 10, "0123456789");
    int length = 0;
    if (!n)
        out[length++] = '0';
    memcpy(out + length, tmp + sizeof tmp - n, n);
    length += n;
    if (precision || alternate)
        out[length++] = '.';
    int m = digits_of(tmp + sizeof tmp, fraction, 10, "0123456789");
    for (int i = m; i < shown; ++i)
        out[length++] = '0';
    memcpy(out + length, tmp + sizeof tmp - m, m);
    length += m;
    for (int i = shown; i < precision && length < 500; ++i)
        out[length++] = '0';
    return length;
}

static void floating(struct sink *s, double v, int conversion, int precision, int width, int flags) {
    char out[520];
    union {
        double d;
        uint64_t u;
    } bits;
    bits.d = v;
    int negative = bits.u >> 63;
    if (negative)
        v = -v;
    int upper = conversion < 'a';
    int kind = conversion | 32;
    if (v != v || v > 1.7976931348623157e308) {
        const char *word = v != v ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        field(s, sign_of(negative, flags), word, 3, 0, width, flags & ~ZERO);
        return;
    }
    if (precision < 0)
        precision = 6;
    if (precision > 400)
        precision = 400;

    /* The decimal exponent. */
    int exponent = 0;
    double m = v;
    if (m != 0.0) {
        while (m >= 10.0) {
            m /= 10.0;
            ++exponent;
        }
        while (m < 1.0) {
            m *= 10.0;
            --exponent;
        }
    }
    int general = kind == 'g';
    if (general) {
        int digits = precision ? precision : 1;
        /* Rounding to that many digits may raise the exponent. */
        double scale = power_of_ten(digits > 17 ? 16 : digits - 1);
        if (m * scale + 0.5 >= 10.0 * scale) {
            ++exponent;
            m = 1.0;
        }
        if (exponent < -4 || exponent >= digits) {
            kind = 'e';
            precision = digits - 1;
        } else {
            kind = 'f';
            precision = digits - 1 - exponent;
        }
    } else if (kind == 'f' && v >= 1.8e19) {
        kind = 'e'; /* the integer part does not fit 64 bits */
    }

    int length;
    if (kind == 'e') {
        double scale = power_of_ten(precision > 17 ? 17 : precision);
        if (m * scale + 0.5 >= 10.0 * scale) {
            m = 1.0;
            ++exponent;
        }
        length = fixed(out, m, precision, flags & ALTERNATE);
    } else {
        length = fixed(out, v, precision, flags & ALTERNATE);
    }
    if (general && !(flags & ALTERNATE) && memchr(out, '.', length)) {
        while (out[length - 1] == '0')
            --length;
        if (out[length - 1] == '.')
            --length;
    }
    if (kind == 'e') {
        out[length++] = upper ? 'E' : 'e';
        out[length++] = exponent < 0 ? '-' : '+';
        int e = exponent < 0 ? -exponent : exponent;
        if (e >= 100)
            out[length++] = '0' + e / 100;
        out[length++] = '0' + e / 10 % 10;
        out[length++] = '0' + e % 10;
    }
    field(s, sign_of(negative, flags), out, length, 0, width, flags);
}

static void format_to(struct sink *s, const char *format, va_list ap) {
    for (; *format; ++format) {
        if (*format != '%') {
            emit(s, *format);
            continue;
        }
        int flags = 0, width = 0, precision = -1, longs = 0, shorts = 0;
        for (;; ++format) {
            char c = format[1];
            if (c == '-') flags |= LEFT;
            else if (c == '0') flags |= ZERO;
            else if (c == '+') flags |= PLUS;
            else if (c == ' ') flags |= SPACE;
            else if (c == '#') flags |= ALTERNATE;
            else break;
        }
        ++format;
        if (*format == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                flags |= LEFT;
                width = -width;
            }
            ++format;
        } else {
            while (*format >= '0' && *format <= '9')
                width = width * 10 + *format++ - '0';
        }
        if (*format == '.') {
            ++format;
            precision = 0;
            if (*format == '*') {
                precision = va_arg(ap, int);
                ++format;
            } else {
                while (*format >= '0' && *format <= '9')
                    precision = precision * 10 + *format++ - '0';
            }
        }
        for (;; ++format) {
            if (*format == 'l') ++longs;
            else if (*format == 'j') longs = 2;
            else if (*format == 'h') ++shorts;
            else if (*format != 'z' && *format != 't' && *format != 'L') break;
        }

        char buffer[24];
        char *end = buffer + sizeof buffer;
        char conversion = *format;
        switch (conversion) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'p': {
            unsigned long long v;
            int negative = 0;
            if (conversion == 'd' || conversion == 'i') {
                long long i;
                if (longs >= 2)
                    i = va_arg(ap, long long);
                else
                    i = va_arg(ap, int);
                if (shorts == 1) i = (short)i;
                if (shorts >= 2) i = (signed char)i;
                negative = i < 0;
                v = negative ? 0ull - (unsigned long long)i : (unsigned long long)i;
            } else if (conversion == 'p') {
                v = (uintptr_t)va_arg(ap, void *);
                flags |= ALTERNATE;
            } else {
                if (longs >= 2)
                    v = va_arg(ap, unsigned long long);
                else
                    v = va_arg(ap, unsigned);
                if (shorts == 1) v = (unsigned short)v;
                if (shorts >= 2) v = (unsigned char)v;
            }
            unsigned base = conversion == 'o' ? 8 : conversion == 'd' || conversion == 'i' || conversion == 'u' ? 10 : 16;
            int n = digits_of(end, v, base, conversion == 'X' ? "0123456789ABCDEF" : "0123456789abcdef");
            int least = precision < 0 ? 1 : precision;
            int zeros = least > n ? least - n : 0;
            const char *prefix = "";
            if (conversion == 'd' || conversion == 'i')
                prefix = sign_of(negative, flags);
            else if ((flags & ALTERNATE) && base == 16 && (v || conversion == 'p'))
                prefix = conversion == 'X' ? "0X" : "0x";
            else if ((flags & ALTERNATE) && base == 8 && !zeros)
                zeros = 1;
            if (precision >= 0)
                flags &= ~ZERO;
            field(s, prefix, end - n, n, zeros, width, flags);
            break;
        }
        case 'c': {
            char c = va_arg(ap, int);
            field(s, "", &c, 1, 0, width, flags & ~ZERO);
            break;
        }
        case 's': {
            const char *text = va_arg(ap, const char *);
            if (!text)
                text = "(null)";
            int n = 0;
            while ((precision < 0 || n < precision) && text[n])
                ++n;
            field(s, "", text, n, 0, width, flags & ~ZERO);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
            floating(s, va_arg(ap, double), conversion, precision, width, flags);
            break;
        case '%':
            emit(s, '%');
            break;
        case 0:
            return;
        default:
            emit(s, '%');
            emit(s, conversion);
        }
    }
}

int vfprintf(FILE *f, const char *format, va_list ap) {
    struct sink s = {f, 0, 0, 0};
    format_to(&s, format, ap);
    __cc_stream_done(f);
    return ferror(f) ? -1 : (int)s.length;
}

int vsnprintf(char *text, size_t size, const char *format, va_list ap) {
    struct sink s = {0, text, size, 0};
    format_to(&s, format, ap);
    if (size)
        text[s.length < size ? s.length : size - 1] = 0;
    return s.length;
}

int vsprintf(char *text, const char *format, va_list ap) { return vsnprintf(text, (size_t)-1, format, ap); }
int vprintf(const char *format, va_list ap) { return vfprintf(stdout, format, ap); }

int printf(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vfprintf(stdout, format, ap);
    va_end(ap);
    return n;
}

int fprintf(FILE *f, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vfprintf(f, format, ap);
    va_end(ap);
    return n;
}

int sprintf(char *text, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(text, (size_t)-1, format, ap);
    va_end(ap);
    return n;
}

int snprintf(char *text, size_t size, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(text, size, format, ap);
    va_end(ap);
    return n;
}
