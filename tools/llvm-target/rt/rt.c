/* The few library functions that the compiler calls for itself. */
typedef unsigned int size_t;

void *memcpy(void *d, const void *s, size_t n) {
  unsigned char *dd = d;
  const unsigned char *ss = s;
  while (n--)
    *dd++ = *ss++;
  return d;
}

void *memmove(void *d, const void *s, size_t n) {
  unsigned char *dd = d;
  const unsigned char *ss = s;
  if (dd < ss) {
    while (n--)
      *dd++ = *ss++;
  } else {
    dd += n;
    ss += n;
    while (n--)
      *--dd = *--ss;
  }
  return d;
}

void *memset(void *d, int c, size_t n) {
  unsigned char *dd = d;
  while (n--)
    *dd++ = (unsigned char)c;
  return d;
}

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = a, *y = b;
  for (; n; n--, x++, y++)
    if (*x != *y)
      return *x - *y;
  return 0;
}

typedef unsigned long long u64;
typedef long long i64;

static u64 udivmod(u64 n, u64 d, u64 *rem) {
  u64 q = 0, r = 0;
  for (int i = 63; i >= 0; i--) {
    r = (r << 1) | ((n >> i) & 1);
    if (r >= d) {
      r -= d;
      q |= (u64)1 << i;
    }
  }
  if (rem)
    *rem = r;
  return q;
}

u64 __udivdi3(u64 n, u64 d) { return udivmod(n, d, 0); }
u64 __umoddi3(u64 n, u64 d) {
  u64 r;
  udivmod(n, d, &r);
  return r;
}
i64 __divdi3(i64 n, i64 d) {
  int neg = (n < 0) != (d < 0);
  u64 q = udivmod(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, 0);
  return neg ? -(i64)q : (i64)q;
}
i64 __moddi3(i64 n, i64 d) {
  u64 r;
  udivmod(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, &r);
  return n < 0 ? -(i64)r : (i64)r;
}
