/* A small libm for the stb WAL: SRC32 has no FPU and the toolchain provides
 * only sqrt/fmod/fabs, so these are plain double code over SoftFloat. Inputs
 * are the ranges stb uses; relative error is around 1e-15 (tests/stb). */
#include <math.h>
#include <stdint.h>

typedef union {
    double d;
    uint64_t u;
} bits;

#define LN2_HI 6.93147180369123816490e-01
#define LN2_LO 1.90821492927058770002e-10
#define PIO2_HI 1.57079632673412561417e+00
#define PIO2_LO 6.07710050650619224932e-11
#define PI 3.14159265358979323846
#define INF (__builtin_inf())
#define NOTANUMBER (__builtin_nan(""))

double stb_floor(double x) {
    bits b = {x};
    int e = (int)((b.u >> 52) & 0x7FF) - 1023;
    if (e >= 52)
        return x; /* already an integer, an infinity or a NaN */
    if (e < 0) {
        if ((b.u << 1) == 0)
            return x; /* keep the sign of zero */
        return (b.u >> 63) ? -1.0 : 0.0;
    }
    uint64_t fraction = 0x000FFFFFFFFFFFFFull >> e;
    if ((b.u & fraction) == 0)
        return x;
    int negative = (int)(b.u >> 63);
    b.u &= ~fraction;
    return negative ? b.d - 1.0 : b.d;
}

double stb_ceil(double x) { return -stb_floor(-x); }

double stb_ldexp(double x, int exponent) {
    while (exponent > 1023) {
        x *= 0x1p1023;
        exponent -= 1023;
    }
    while (exponent < -1022) {
        x *= 0x1p-1022;
        exponent += 1022;
    }
    bits b;
    b.u = (uint64_t)(exponent + 1023) << 52;
    return x * b.d;
}

double stb_frexp(double x, int *exponent) {
    bits b = {x};
    int e = (int)((b.u >> 52) & 0x7FF);
    *exponent = 0;
    if (e == 0x7FF || x == 0.0)
        return x;
    if (e == 0) { /* subnormal */
        b.d = x * 0x1p64;
        e = (int)((b.u >> 52) & 0x7FF) - 64;
    }
    *exponent = e - 1022;
    b.u = (b.u & 0x800FFFFFFFFFFFFFull) | (1022ull << 52);
    return b.d;
}

double stb_exp(double x) {
    if (x != x)
        return x;
    if (x > 709.78)
        return INF;
    if (x < -745.2)
        return 0.0;
    int k = (int)stb_floor(x / (LN2_HI + LN2_LO) + 0.5);
    double r = (x - k * LN2_HI) - k * LN2_LO; /* |r| <= ln2 / 2 */
    double sum = 1.0;
    for (int i = 13; i > 0; --i)
        sum = 1.0 + sum * r / i;
    return stb_ldexp(sum, k);
}

double stb_log(double x) {
    if (x != x || x == INF)
        return x;
    if (x < 0.0)
        return NOTANUMBER;
    if (x == 0.0)
        return -INF;
    int e;
    double m = stb_frexp(x, &e);
    if (m < 0.70710678118654752440) {
        m *= 2.0;
        --e;
    }
    /* log m = 2 atanh s, s = (m - 1) / (m + 1), |s| < 0.172 */
    double s = (m - 1.0) / (m + 1.0), s2 = s * s, sum = 0.0;
    for (int i = 21; i > 0; i -= 2)
        sum = sum * s2 + 1.0 / i;
    return e * LN2_HI + (2.0 * s * sum + e * LN2_LO);
}

double stb_pow(double x, double y) {
    if (y == 0.0 || x == 1.0)
        return 1.0;
    if (x != x || y != y)
        return NOTANUMBER;
    int integer = stb_floor(y) == y;
    /* Small integer powers by multiplication: stb_vorbis compares them exactly. */
    if (integer && y >= -64.0 && y <= 64.0) {
        int n = (int)y;
        unsigned int count = n < 0 ? (unsigned int)-n : (unsigned int)n;
        double result = 1.0, base = x;
        for (; count; count >>= 1) {
            if (count & 1u)
                result *= base;
            if (count > 1u)
                base *= base;
        }
        return n < 0 ? 1.0 / result : result;
    }
    if (x == 0.0)
        return y > 0.0 ? 0.0 : INF;
    if (x < 0.0) {
        if (!integer)
            return NOTANUMBER;
        double result = stb_exp(y * stb_log(-x));
        return stb_floor(y * 0.5) * 2.0 == y ? result : -result;
    }
    return stb_exp(y * stb_log(x));
}

/* sin and cos on |r| <= pi/4 */
static double sin_poly(double r) {
    double r2 = r * r, sum = 1.0;
    for (int i = 17; i > 1; i -= 2)
        sum = 1.0 - sum * r2 / (double)(i * (i - 1));
    return r * sum;
}

static double cos_poly(double r) {
    double r2 = r * r, sum = 1.0;
    for (int i = 18; i > 0; i -= 2)
        sum = 1.0 - sum * r2 / (double)(i * (i - 1));
    return sum;
}

static double circular(double x, int shift) {
    if (x != x || x == INF || x == -INF)
        return NOTANUMBER;
    double n = stb_floor(x / (PIO2_HI + PIO2_LO) + 0.5);
    double r = (x - n * PIO2_HI) - n * PIO2_LO;
    switch (((int)fmod(n, 4.0) + shift + 4) & 3) {
    case 0: return sin_poly(r);
    case 1: return cos_poly(r);
    case 2: return -sin_poly(r);
    default: return -cos_poly(r);
    }
}

double stb_sin(double x) { return circular(x, 0); }
double stb_cos(double x) { return circular(x, 1); }

/* atan of t >= 0: halve the angle twice, then the series on |u| < 0.2. */
static double arc_tangent(double t) {
    int invert = t > 1.0;
    if (invert)
        t = 1.0 / t;
    t = t / (1.0 + sqrt(1.0 + t * t));
    t = t / (1.0 + sqrt(1.0 + t * t));
    double t2 = t * t, sum = 0.0;
    for (int i = 23; i > 0; i -= 2)
        sum = 1.0 / i - sum * t2;
    double angle = 4.0 * t * sum;
    return invert ? PI / 2.0 - angle : angle;
}

double stb_acos(double x) {
    if (!(x >= -1.0 && x <= 1.0))
        return NOTANUMBER;
    if (x == -1.0)
        return PI;
    double angle = 2.0 * arc_tangent(sqrt((1.0 - x) / (1.0 + x)));
    return angle;
}
