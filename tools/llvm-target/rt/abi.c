/* Checks the SRC32 calling convention of doc/spec_ABI.md against hand-written
   assembly (abi_stubs.s). status is 0 when every check passed, else the
   1-based number of the first check that failed. */
typedef unsigned int u32;
typedef unsigned long long u64;

struct S3 { char c[3]; };
struct S2 { int x, y; };
struct Big { int v[5]; };
struct L8 { long long x; };
struct D8 { double d; };

extern u32 probe_mem[16];
extern u32 stub_r1, stub_r2;
extern unsigned char big_buf[32];

extern int probe_p1(int a, long long b, short c, unsigned char d, struct S3 s, int e, double f, int g, int h);
extern int probe_p2(int a, int b, int c, int d, int e, int f, int g, double h, int i);
extern int probe_p3(char a, struct S2 s, long long l, struct Big big, int z);
extern int probe_p4(struct L8 s, int a, struct D8 d2, int b);
extern int probe_p5(int fmt, ...);

extern void stub_mixed(void), stub_stack(void), stub_double(void), stub_s3(void), stub_big(void),
    stub_uchar(void), stub_schar(void);

/* callees called by the stubs */
long long f_mixed(int a, long long b, short c, unsigned char d) { return a + b + c + d; }

int f_stack(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9, int a10) {
  return ((((((((a1 * 3 + a2) * 3 + a3) * 3 + a4) * 3 + a5) * 3 + a6) * 3 + a7) * 3 + a8) * 3 + a9) * 3 + a10;
}

double f_dbl(int a, double b, int c) {
  union { double d; u64 u; } x;
  x.d = b;
  x.u += c + ((u64)a << 32);
  return x.d;
}

struct S3 f_s3(struct S3 s) {
  struct S3 r;
  r.c[0] = s.c[2];
  r.c[1] = s.c[1];
  r.c[2] = s.c[0];
  return r;
}

struct Big f_big(int x) {
  struct Big b;
  for (int i = 0; i < 5; i++)
    b.v[i] = x * (i + 1);
  return b;
}

unsigned char f_uchar(void) { return 200; }
signed char f_schar(void) { return -3; }

volatile u32 status = 0xDEADBEEF;
static int step;
#define CHECK(cond) do { step++; if (!(cond)) { status = step; return 1; } } while (0)

static void clear(void) { for (int i = 0; i < 16; i++) probe_mem[i] = 0x5A5A5A5A; }

int main(void) {
  /* the compiled code calls the stubs' callees: C -> C is not what we test; the
     stubs call the callees with registers set by hand */
  stub_mixed();
  CHECK(stub_r1 == 0x00010002u);
  CHECK(stub_r2 == 0x000300C4u);

  stub_stack();
  {
    int e = 1;
    for (int v = 2; v <= 10; v++) e = e * 3 + v;
    CHECK(stub_r1 == (u32)e);
  }

  stub_double();
  CHECK(stub_r1 == 0x40040003u);
  CHECK(stub_r2 == 4u);

  stub_s3();
  CHECK((stub_r1 & 0xFFFFFF00u) == 0x0C0B0A00u);

  stub_big();
  CHECK(stub_r1 == (u32)(unsigned long)big_buf);
  for (int i = 0; i < 5; i++)
    CHECK(((u32 *)big_buf)[i] == (u32)(9 * (i + 1)));

  stub_uchar();
  CHECK(stub_r1 == 200u);
  stub_schar();
  CHECK(stub_r1 == 0xFFFFFFFDu);

  /* arguments set by the compiler, read back by the probe */
  {
    struct S3 s = {{1, 2, 3}};
    clear();
    int r = probe_p1(1, 0x1122334455667788LL, -2, 0xF0, s, 5, 1.5, 7, 8);
    CHECK(r == 0xAA);
    CHECK(probe_mem[0] == 1u);
    CHECK(probe_mem[2] == 0x11223344u && probe_mem[3] == 0x55667788u);
    CHECK(probe_mem[4] == 0xFFFFFFFEu);
    CHECK(probe_mem[5] == 0xF0u);
    CHECK((probe_mem[6] & 0xFFFFFF00u) == 0x01020300u);
    CHECK(probe_mem[7] == 5u);
    CHECK(probe_mem[8] == 0x3FF80000u && probe_mem[9] == 0u);
    CHECK(probe_mem[10] == 7u && probe_mem[11] == 8u);
  }
  {
    clear();
    probe_p2(1, 2, 3, 4, 5, 6, 7, 2.5, 9);
    for (int i = 0; i < 7; i++)
      CHECK(probe_mem[i] == (u32)(i + 1));
    CHECK(probe_mem[8] == 0x40040000u && probe_mem[9] == 0u && probe_mem[10] == 9u);
  }
  {
    struct S2 s = {0x11, 0x22};
    struct Big big = {{10, 20, 30, 40, 50}};
    clear();
    probe_p3(200, s, 0x0102030405060708LL, big, 77);
    CHECK(probe_mem[0] == 200u);
    CHECK(probe_mem[1] == 0x11u && probe_mem[2] == 0x22u);
    CHECK(probe_mem[4] == 0x01020304u && probe_mem[5] == 0x05060708u);
    CHECK(probe_mem[6] != 0u);
    {
      const int *p = (const int *)probe_mem[6];
      CHECK(p[0] == 10 && p[4] == 50);
    }
    CHECK(probe_mem[7] == 77u);
  }
  {
    struct L8 l = {0x1111222233334444LL};
    struct D8 d = {2.5};
    clear();
    probe_p4(l, 6, d, 7);
    CHECK(probe_mem[0] == 0x11112222u && probe_mem[1] == 0x33334444u);
    CHECK(probe_mem[2] == 6u);
    CHECK(probe_mem[4] == 0x40040000u && probe_mem[5] == 0u);
    CHECK(probe_mem[6] == 7u);
  }
  {
    clear();
    probe_p5(1, 2, 3LL, 4.5, 'c');
    CHECK(probe_mem[0] == 1u && probe_mem[1] == 2u);
    CHECK(probe_mem[3] == 3u);
    CHECK(probe_mem[4] == 0x40120000u && probe_mem[5] == 0u);
    CHECK(probe_mem[6] == 99u);
  }
  status = 0;
  return 0;
}
