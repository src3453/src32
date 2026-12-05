// 64-bit helpers the SRC32 code generator calls. Everything here uses only the
// operations that are generated inline (add, subtract, compare, logic) on
// 64-bit values, and shifts only on 32-bit words.

typedef unsigned long long u64;
typedef long long i64;

// Big-endian: the high word comes first.
union words {
  u64 u;
  struct {
    unsigned hi;
    unsigned lo;
  } w;
};

u64 __ashldi3(u64 value, int count) {
  union words v, r;
  v.u = value;
  count &= 63;
  if (count == 0)
    return value;
  if (count < 32) {
    r.w.hi = (v.w.hi << count) | (v.w.lo >> (32 - count));
    r.w.lo = v.w.lo << count;
  } else {
    r.w.hi = v.w.lo << (count - 32);
    r.w.lo = 0;
  }
  return r.u;
}

u64 __lshrdi3(u64 value, int count) {
  union words v, r;
  v.u = value;
  count &= 63;
  if (count == 0)
    return value;
  if (count < 32) {
    r.w.lo = (v.w.lo >> count) | (v.w.hi << (32 - count));
    r.w.hi = v.w.hi >> count;
  } else {
    r.w.lo = v.w.hi >> (count - 32);
    r.w.hi = 0;
  }
  return r.u;
}

i64 __ashrdi3(i64 value, int count) {
  union words v, r;
  v.u = value;
  count &= 63;
  if (count == 0)
    return value;
  int hi = v.w.hi;
  if (count < 32) {
    r.w.lo = (v.w.lo >> count) | (v.w.hi << (32 - count));
    r.w.hi = hi >> count;
  } else {
    r.w.lo = hi >> (count - 32);
    r.w.hi = hi >> 31;
  }
  return r.u;
}

// Restoring division. Division by zero returns 0, as DIVU does.
static u64 divide(u64 a, u64 b, u64 *rem) {
  union words n, q;
  n.u = a;
  q.u = 0;
  u64 r = 0;
  if (b == 0) {
    *rem = 0;
    return 0;
  }
  for (int i = 63; i >= 0; i--) {
    unsigned bit = i >= 32 ? (n.w.hi >> (i - 32)) & 1 : (n.w.lo >> i) & 1;
    int carry = (r >= 0x8000000000000000ULL);
    r += r;
    if (bit)
      r += 1;
    if (carry || r >= b) {
      r -= b;
      if (i >= 32)
        q.w.hi |= 1u << (i - 32);
      else
        q.w.lo |= 1u << i;
    }
  }
  *rem = r;
  return q.u;
}

u64 __udivdi3(u64 a, u64 b) {
  u64 rem;
  return divide(a, b, &rem);
}

u64 __umoddi3(u64 a, u64 b) {
  u64 rem;
  divide(a, b, &rem);
  return rem;
}

i64 __divdi3(i64 a, i64 b) {
  u64 rem;
  u64 q = divide(a < 0 ? -(u64)a : a, b < 0 ? -(u64)b : b, &rem);
  return (a < 0) != (b < 0) ? -q : q;
}

i64 __moddi3(i64 a, i64 b) {
  u64 rem;
  divide(a < 0 ? -(u64)a : a, b < 0 ? -(u64)b : b, &rem);
  return a < 0 ? -rem : rem;
}
