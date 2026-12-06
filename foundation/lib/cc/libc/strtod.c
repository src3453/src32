/* Decimal floating point input. The digits are collected as an integer and
 * scaled by a power of ten, so the result may be off by an ulp or so; hex
 * floating constants are exact. */
#include <ctype.h>
#include <stdlib.h>

double strtod(const char *s, char **end) {
    const char *p = s;
    while (isspace((unsigned char)*p))
        ++p;
    int negative = *p == '-';
    if (*p == '+' || *p == '-')
        ++p;
    int hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
    if (hex)
        p += 2;
    unsigned base = hex ? 16 : 10;
    unsigned long long mantissa = 0;
    int exponent = 0, digits = 0, point = 0;
    for (;; ++p) {
        if (*p == '.' && !point) {
            point = 1;
            continue;
        }
        if (!(hex ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p)))
            break;
        unsigned d = isdigit((unsigned char)*p) ? *p - '0' : tolower((unsigned char)*p) - 'a' + 10;
        ++digits;
        if (mantissa <= (0xFFFFFFFFFFFFFFFFull - d) / base) {
            mantissa = mantissa * base + d;
            if (point)
                --exponent;
        } else if (!point) {
            ++exponent;
        }
    }
    if (!digits) {
        if (end)
            *end = (char *)s;
        return 0.0;
    }
    int scale = 0;
    if (hex ? (*p == 'p' || *p == 'P') : (*p == 'e' || *p == 'E')) {
        const char *q = p + 1;
        int sign = *q == '-' ? -1 : 1;
        if (*q == '+' || *q == '-')
            ++q;
        if (isdigit((unsigned char)*q)) {
            for (; isdigit((unsigned char)*q); ++q)
                if (scale < 100000)
                    scale = scale * 10 + *q - '0';
            scale *= sign;
            p = q;
        }
    }
    if (end)
        *end = (char *)p;
    double value = (double)mantissa;
    int power = hex ? exponent * 4 + scale : exponent + scale;
    double step = hex ? 2.0 : 10.0;
    unsigned n = power < 0 ? -power : power;
    if (n > 2000)
        n = 2000;
    /* In parts, so that small results do not overflow the divisor. */
    while (n && value != 0.0) {
        unsigned part = n > 300 ? 300 : n;
        double factor = 1.0, square = step;
        for (unsigned k = part; k; k >>= 1, square *= square)
            if (k & 1)
                factor *= square;
        value = power < 0 ? value / factor : value * factor;
        n -= part;
    }
    return negative ? -value : value;
}

float strtof(const char *s, char **end) { return strtod(s, end); }
long double strtold(const char *s, char **end) { return strtod(s, end); }
double atof(const char *s) { return strtod(s, 0); }
