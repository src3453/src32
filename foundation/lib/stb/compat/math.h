#ifndef FOUNDATION_STB_MATH_H
#define FOUNDATION_STB_MATH_H
/* The libm functions the stb sources use (libm.c). They are renamed so that
 * Clang does not turn the calls into intrinsics the backend cannot lower.
 * sqrt and fmod come from the toolchain (SoftFloat). */
double stb_floor(double x);
double stb_ceil(double x);
double stb_ldexp(double x, int exponent);
double stb_frexp(double x, int *exponent);
double stb_exp(double x);
double stb_log(double x);
double stb_pow(double x, double y);
double stb_sin(double x);
double stb_cos(double x);
double stb_acos(double x);
double sqrt(double x);
double fmod(double x, double y);
float sqrtf(float x);

#define fabs(x) __builtin_fabs(x)
#define fabsf(x) __builtin_fabsf(x)
#define floor(x) stb_floor(x)
#define ceil(x) stb_ceil(x)
#define floorf(x) ((float)stb_floor((double)(x)))
#define ceilf(x) ((float)stb_ceil((double)(x)))
#define ldexp(x, e) stb_ldexp(x, e)
#define frexp(x, e) stb_frexp(x, e)
#define exp(x) stb_exp(x)
#define log(x) stb_log(x)
#define pow(x, y) stb_pow(x, y)
#define sin(x) stb_sin(x)
#define cos(x) stb_cos(x)
#define acos(x) stb_acos(x)
#endif
