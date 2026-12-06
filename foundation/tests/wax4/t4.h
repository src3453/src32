/* The libraries of the WAX v4 guest test (test_wax4_guest.py). */
#include <stdarg.h>
#include <stdint.h>

typedef int (*t4_unary)(int);

extern int t4_counter;
extern char t4_blob[6000];
extern int *t4_pointer;

int t4_sum(void);
const char *t4_name(int i);
t4_unary t4_get(void);
int (*t4_self(void))(void); /* &t4_sum, as the library sees it */
int t4_apply(t4_unary f, int x);
int t4_var(int n, ...);
int t4_narrow(signed char a, unsigned char b, short c, unsigned short d);
long long t4_wide(long long x, double y);
float t4_float(float x, float y);
const char *t4_log(void);
void t4_trace(char c);
/* The program imports these weakly (T4_WEAK); the library the test runs with
 * leaves out t4_gone. */
#ifndef T4_WEAK
#define T4_WEAK
#endif
int t4_here(void) T4_WEAK;
int t4_gone(void) T4_WEAK;

int d1(void);
int d2(void);
int d3(void);
int d4(void);
