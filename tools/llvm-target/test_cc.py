"""The SRC32 C compiler (Clang + the LLVM backend) and its ABI.

Needs clang and ld.lld built with the SRC32 target (llvm-project, branch
src32): SRC32_CLANG and SRC32_LLD, plus src32_testbench (SRC32_TESTBENCH, or
target/release). The tests skip when a tool is missing.

A C program is compiled, linked at address 0 with rt/crt0.s and rt/rt.c, and
run on the testbench. Each program writes 0 to `status` when every check
passed, or the 1-based number of the first failing check.
"""

import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from elfutil import which_src32

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RT = HERE / "rt"
CLANG = os.environ.get("SRC32_CLANG") or which_src32("clang")
OBJCOPY = os.environ.get("SRC32_OBJCOPY") or shutil.which("llvm-objcopy") or str(Path(CLANG or "clang").with_name("llvm-objcopy" + (".exe" if os.name == "nt" else "")))
LLD = os.environ.get("SRC32_LLD") or which_src32("ld.lld")
TESTBENCH = os.environ.get("SRC32_TESTBENCH") or str(ROOT / "target" / "release" / "src32_testbench.exe")
if not Path(TESTBENCH).exists():
    TESTBENCH = str(ROOT / "target" / "release" / "src32_testbench")

M32 = 0xFFFFFFFF
M64 = 0xFFFFFFFFFFFFFFFF


def s32(x):
    x &= M32
    return x - (1 << 32) if x & 0x80000000 else x


def s64(x):
    x &= M64
    return x - (1 << 64) if x & (1 << 63) else x


def trunc_div(a, b):
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


def trunc_mod(a, b):
    return a - trunc_div(a, b) * b


def compiler_rt():
    """(sources, cflags) of the compiler-rt soft-float routines, or None."""
    root = os.environ.get("SRC32_COMPILER_RT") or str(Path(__file__).resolve().parents[3] / "llvm-project" / "compiler-rt" / "lib" / "builtins")
    root = Path(root)
    names = ("fp_mode adddf3 subdf3 muldf3 divdf3 comparedf2 fixdfsi fixunsdfsi floatsidf floatunsidf extendsfdf2 truncdfsf2 "
             "fixdfdi floatdidf fixunsdfdi floatundidf negdf2").split()
    files = [root / f"{n}.c" for n in names]
    if not all(f.exists() for f in files):
        return None
    return files, ["-I", str(root)]


class Program:
    """Compile, link and run one C program."""

    def __init__(self, test, source, extra_sources=(), opt="-O1", cflags=(), script=None):
        self.dir = Path(test.tmp.name)
        self.test = test
        (self.dir / "prog.c").write_text(source)
        objs = []
        for name, src in [("prog.c", self.dir / "prog.c"), ("rt.c", RT / "rt.c"),
                          ("crt0.s", RT / "crt0.s")] + [(Path(e).name, Path(e)) for e in extra_sources]:
            obj = self.dir / (Path(name).stem + ".o")
            args = [CLANG, "--target=src32", "-mcpu=cpt32", "-ffreestanding", "-fno-builtin", "-fno-math-errno", opt, "-c",
                    str(src), "-o", str(obj), *cflags]
            if name == "rt.c":
                args.append("-fno-builtin")
            proc = subprocess.run(args, capture_output=True, text=True)
            test.assertEqual(proc.returncode, 0, f"{name}: {proc.stderr}")
            objs.append(str(obj))
        self.elf = self.dir / "prog.elf"
        self.bin = self.dir / "prog.bin"
        proc = subprocess.run([LLD, "-m", "elf32src32", "-T", str(script or RT / "link.ld"), "-z", "noseparate-code",
                               *objs, "-o", str(self.elf)], capture_output=True, text=True)
        test.assertEqual(proc.returncode, 0, proc.stderr)
        # the flat image comes from the linked ELF: lld's own --oformat=binary
        # drops .tbss and so lays out thread-local offsets differently
        proc = subprocess.run([OBJCOPY, "-O", "binary", str(self.elf), str(self.bin)], capture_output=True, text=True)
        test.assertEqual(proc.returncode, 0, proc.stderr)

    def symbol(self, name):
        from elfutil import Elf32BE
        for n, value, *_ in Elf32BE(self.elf.read_bytes()).symbols():
            if n == name:
                return value
        raise KeyError(name)

    def run(self, cpu="pipeline", frames=3):
        status = self.symbol("status")
        args = [TESTBENCH, str(self.bin), "--cpu", cpu, "--frames", str(frames), "--skip-render-checks"]
        for i in range(4):
            args += ["--expect-final-mem-u8", f"{status + i}=0"]
        proc = subprocess.run(args, capture_output=True, text=True, cwd=self.dir)
        if proc.returncode != 0:
            m = re.search(r"final memory 0x([0-9A-F]+)\s*left: (\d+)", proc.stderr.replace("\r", ""))
            what = f"status byte at +{int(m.group(1), 16) - status} is {m.group(2)}" if m else proc.stderr[-1500:]
            return what
        return None


HARNESS = r"""
typedef unsigned int u32;
typedef struct { u32 (*fn)(void); u32 expected; } Case;
volatile u32 status = 0xDEADBEEF;
#define N (sizeof(cases) / sizeof(cases[0]))
int main(void) {
  for (u32 i = 0; i < N; i++)
    if (cases[i].fn() != cases[i].expected) { status = i + 1; return 1; }
  status = 0;
  return 0;
}
"""

INTS = [0, 1, 2, 3, 7, 31, 32, 100, 255, 256, 32767, 32768, 65535, 65536, 0x12345678,
        0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFF8000, 0xFFFF7FFF, 0xDEADBEEF]


def int_cases():
    """(name, c expression over volatile int/unsigned A and B, expected)."""
    out = []
    pairs = [(a, b) for a in INTS for b in (1, 3, 31, 0x7FFFFFFF, 0x80000001, 0xFFFFFFFF, 65535, 100)]
    for a, b in pairs:
        sa, sb = s32(a), s32(b)
        t = f"{a}u,{b}u"
        out += [
            (f"add {t}", "UA + UB", a + b),
            (f"sub {t}", "UA - UB", a - b),
            (f"mul {t}", "UA * UB", a * b),
            (f"and {t}", "UA & UB", a & b),
            (f"or {t}", "UA | UB", a | b),
            (f"xor {t}", "UA ^ UB", a ^ b),
            (f"udiv {t}", "UA / UB", a // b),
            (f"urem {t}", "UA % UB", a % b),
            (f"ult {t}", "UA < UB", int(a < b)),
            (f"ule {t}", "UA <= UB", int(a <= b)),
            (f"ugt {t}", "UA > UB", int(a > b)),
            (f"uge {t}", "UA >= UB", int(a >= b)),
            (f"eq {t}", "UA == UB", int(a == b)),
            (f"ne {t}", "UA != UB", int(a != b)),
            (f"slt {t}", "SA < SB", int(sa < sb)),
            (f"sle {t}", "SA <= SB", int(sa <= sb)),
            (f"sgt {t}", "SA > SB", int(sa > sb)),
            (f"sge {t}", "SA >= SB", int(sa >= sb)),
            (f"shl {t}", "UA << (UB & 31)", a << (b & 31)),
            (f"shr {t}", "UA >> (UB & 31)", a >> (b & 31)),
            (f"sar {t}", "(u32)(SA >> (UB & 31))", sa >> (b & 31)),
            (f"smul {t}", "(u32)(SA * SB)", sa * sb),
            (f"sel {t}", "SA < SB ? UA : UB", a if sa < sb else b),
        ]
        if not (sa == -(1 << 31) and sb == -1):
            out += [(f"sdiv {t}", "(u32)(SA / SB)", trunc_div(sa, sb)),
                    (f"srem {t}", "(u32)(SA % SB)", trunc_mod(sa, sb))]
        # high half of the product: the compiler expands MULHU from MULH
        out.append((f"umulh {t}", "(u32)(((unsigned long long)UA * UB) >> 32)", (a * b) >> 32))
        out.append((f"smulh {t}", "(u32)(((long long)SA * SB) >> 32)", (sa * sb) >> 32))
    return out


def long_cases():
    vals = [0, 1, 0xFFFFFFFF, 0x100000000, 0x123456789ABCDEF0, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000,
            0xFFFFFFFFFFFFFFFF, 0xFFFFFFFE00000001, 12345678901234]
    out = []
    for a in vals:
        for b in (1, 7, 0xFFFFFFFF, 0x100000001, 0xFFFFFFFFFFFFFFFD, 0x123456789):
            sa, sb = s64(a), s64(b)
            t = f"{a}ull,{b}ull"
            fold = "(u32)(R ^ (R >> 32))"
            for name, expr, val in [
                ("add", "UA + UB", a + b), ("sub", "UA - UB", a - b), ("mul", "UA * UB", a * b),
                ("and", "UA & UB", a & b), ("xor", "UA ^ UB", a ^ b), ("udiv", "UA / UB", a // b),
                ("umod", "UA % UB", a % b), ("shl", "UA << (UB & 63)", a << (b & 63)),
                ("shr", "UA >> (UB & 63)", a >> (b & 63)),
            ]:
                out.append((f"{name}64 {t}", f"(R = {expr}, {fold})", ((val & M64) ^ ((val & M64) >> 32)) & M32))
            out.append((f"sar64 {t}", f"(R = (unsigned long long)(SA >> (UB & 63)), {fold})",
                        ((sa >> (b & 63)) & M64 ^ ((sa >> (b & 63)) & M64) >> 32) & M32))
            for name, op, val in [("lt", "<", sa < sb), ("ult", "<", a < b), ("eq", "==", a == b)]:
                sign = "SA" if name == "lt" else "UA"
                other = "SB" if name == "lt" else "UB"
                out.append((f"{name}64 {t}", f"{sign} {op} {other}", int(val)))
            if sb != 0 and not (sa == -(1 << 63) and sb == -1):
                q, r = trunc_div(sa, sb), trunc_mod(sa, sb)
                out.append((f"sdiv64 {t}", f"(R = (unsigned long long)(SA / SB), {fold})",
                            ((q & M64) ^ ((q & M64) >> 32)) & M32))
                out.append((f"smod64 {t}", f"(R = (unsigned long long)(SA % SB), {fold})",
                            ((r & M64) ^ ((r & M64) >> 32)) & M32))
    return out


def build_cases(cases, kind):
    lines = ["typedef unsigned int u32;"]
    if kind == "int":
        lines += ["volatile u32 vua, vub;", "volatile int vsa, vsb;"]
        lines += ["#define UA vua", "#define UB vub", "#define SA vsa", "#define SB vsb"]
    else:
        lines += ["volatile unsigned long long vua, vub;", "volatile long long vsa, vsb;",
                  "static unsigned long long R;",
                  "#define UA vua", "#define UB vub", "#define SA vsa", "#define SB vsb"]
    body = []
    entries = []
    for i, (name, expr, expected) in enumerate(cases):
        m = re.match(r"\w+ (\d+)u(?:ll)?,(\d+)u(?:ll)?", name)
        a, b = int(m.group(1)), int(m.group(2))
        sign = "s" + ("32" if kind == "int" else "64")
        sa = s32(a) if kind == "int" else s64(a)
        sb = s32(b) if kind == "int" else s64(b)
        suffix = "u" if kind == "int" else "ull"
        body.append(f"static u32 c{i}(void) {{ vua = {a}{suffix}; vub = {b}{suffix}; vsa = {sa}"
                    f"{'' if kind == 'int' else 'll'}; vsb = {sb}{'' if kind == 'int' else 'll'}; "
                    f"return (u32)({expr}); }}")
        entries.append(f"  {{c{i}, {expected & M32}u}},")
    return "\n".join(lines + body + ["static const struct { u32 (*fn)(void); u32 expected; } cases[] = {"]
                     + entries + ["};"]) + HARNESS.replace("typedef unsigned int u32;", "").replace(
        "typedef struct { u32 (*fn)(void); u32 expected; } Case;", "")


@unittest.skipUnless(CLANG and LLD and Path(TESTBENCH).exists(),
                     "SRC32_CLANG, SRC32_LLD and src32_testbench are required")
class Compiler(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def check(self, source, opt="-O1", cpu="pipeline", frames=3, **kw):
        prog = Program(self, source, opt=opt, **kw)
        fail = prog.run(cpu, frames)
        self.assertIsNone(fail, fail)
        return prog

    def check_cases(self, cases, kind, opt, chunk=250):
        for start in range(0, len(cases), chunk):
            part = cases[start:start + chunk]
            prog = Program(self, build_cases(part, kind), opt=opt)
            fail = prog.run()
            if fail:
                m = re.search(r"is (\d+)", fail)
                idx = int(m.group(1)) - 1 if m else None
                self.fail(f"case {start + idx} {part[idx][0]!r}: {part[idx][1]}"
                          if idx is not None and idx < len(part) else fail)

    def test_abi_against_handwritten_assembly(self):
        for opt in ("-O0", "-O2"):
            with self.subTest(opt=opt):
                self.check((RT / "abi.c").read_text(), opt=opt, extra_sources=[RT / "abi_stubs.s"])

    def test_memory_and_control_flow(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
signed char sc[4] = {-1, 127, -128, 5};
short sh[3] = {-2, 300, -32768};
unsigned char uc[2] = {200, 7};
struct P { char a; short b; int c; long long d; } gp = {1, -2, 3, 4};
struct B { unsigned a : 3; int b : 5; unsigned c : 9; } bf;
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static int sw(int x) {
  switch (x) { case 0: return 10; case 1: return 21; case 2: return 32; case 3: return 43;
               case 4: return 54; case 5: return 65; case 6: return 76; default: return -1; }
}
static char buf[40];
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  CHECK(sc[0] == -1 && sc[2] == -128 && sc[1] + sc[3] == 132);
  CHECK(sh[0] == -2 && sh[2] == -32768 && sh[1] == 300);
  CHECK(uc[0] + uc[1] == 207);
  CHECK((char)200 == 200);                      /* char is unsigned */
  CHECK(gp.a == 1 && gp.b == -2 && gp.c == 3 && gp.d == 4);
  bf.a = 5; bf.b = -3; bf.c = 300;
  CHECK(bf.a == 5 && bf.b == -3 && bf.c == 300);
  CHECK(fib(15) == 610);
  for (int i = 0; i < 8; i++) CHECK(sw(i) == (i < 7 ? 10 + 11 * i : -1));
  for (int i = 0; i < 40; i++) buf[i] = (char)i;
  struct P q = gp;
  CHECK(q.d == 4 && q.b == -2);
  __builtin_memcpy(buf + 1, buf + 10, 20);
  CHECK(buf[1] == 10 && buf[20] == 29 && buf[21] == 21);
  volatile int z = 0;
  CHECK(1 / (z + 1) == 1 && 7 % (z + 3) == 1 && -7 / (z + 2) == -3 && -7 % (z + 2) == -1);
  CHECK((unsigned)-1 >> 31 == 1 && (-8 >> 1) == -4 && (1u << (z + 31)) == 0x80000000u);
  CHECK(((long long)-5 * 3) == -15 && (0x100000000LL >> 4) == 0x10000000LL);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2", "-Os"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_variadic_functions(self):
        src = r"""
#include <stdarg.h>
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
struct S3 { char c[3]; };
struct S8 { int a, b; };
struct Big { int v[6]; };
static int sum(int n, ...) {
  va_list ap; va_start(ap, n);
  int t = 0;
  for (int i = 0; i < n; i++) t += va_arg(ap, int);
  va_end(ap);
  return t;
}
static int vsum(int n, va_list ap) { int t = 0; for (int i = 0; i < n; i++) t += va_arg(ap, int); return t; }
static int wrap(int n, ...) { va_list ap, bp; va_start(ap, n); va_copy(bp, ap); int a = vsum(n, ap); int b = vsum(n, bp); va_end(ap); return a * 1000 + b; }
/* kinds: i int, l long long, s S3, e S8, b Big, c char */
static long long mix(const char *k, ...) {
  va_list ap; va_start(ap, k);
  long long t = 0;
  for (; *k; k++) {
    switch (*k) {
    case 'i': t = t * 3 + va_arg(ap, int); break;
    case 'l': t = t * 3 + va_arg(ap, long long); break;
    case 's': { struct S3 s = va_arg(ap, struct S3); t = t * 3 + s.c[0] + s.c[1] * 2 + s.c[2] * 4; break; }
    case 'e': { struct S8 s = va_arg(ap, struct S8); t = t * 3 + s.a + s.b; break; }
    case 'b': { struct Big s = va_arg(ap, struct Big); t = t * 3 + s.v[0] + s.v[5]; break; }
    case 'c': t = t * 3 + va_arg(ap, int); break;
    }
  }
  va_end(ap);
  return t;
}
static long long named8(int a, int b, int c, int d, int e, int f, int g, int h, ...) {
  va_list ap; va_start(ap, h);
  long long t = a + b + c + d + e + f + g + h;
  t = t * 7 + va_arg(ap, int);
  t = t * 7 + va_arg(ap, long long);
  return t;
}
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  CHECK(sum(0) == 0);
  CHECK(sum(3, 1, 2, 3) == 6);
  CHECK(sum(7, 1, 2, 3, 4, 5, 6, 7) == 28);
  CHECK(sum(12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) == 78);
  CHECK(wrap(3, 4, 5, 6) == 15015);
  CHECK(wrap(9, 1, 2, 3, 4, 5, 6, 7, 8, 9) == 45045);
  {
    struct S3 s = {{1, 2, 3}};
    struct S8 e = {10, 20};
    struct Big b = {{100, 0, 0, 0, 0, 5}};
    long long r = 0;
    r = 0; r = r * 3 + 4; r = r * 3 + 0x100000005LL; r = r * 3 + (1 + 4 + 12); r = r * 3 + 30; r = r * 3 + 105; r = r * 3 + 65;
    CHECK(mix("ilsebc", 4, 0x100000005LL, s, e, b, 'A') == r);
  }
  CHECK(named8(1, 2, 3, 4, 5, 6, 7, 8, 9, 0x200000003LL) == (36 * 7 + 9) * 7 + 0x200000003LL);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_inline_assembly(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  volatile int va = 40, vb = 2;
  int a = va, b = vb, r;
  __asm__ volatile("ADD %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
  CHECK(r == 42);
  __asm__ volatile("ADDI %0, %1, %2" : "=r"(r) : "r"(a), "I"(-5));
  CHECK(r == 35);
  int mem[2] = {7, 9};
  __asm__ volatile("LD %0, %1" : "=r"(r) : "m"(mem[1]));
  CHECK(r == 9);
  __asm__ volatile("ST %1, %0" : "=m"(mem[0]) : "r"(a));
  CHECK(mem[0] == 40);
  register int x __asm__("r5") = 11;
  __asm__ volatile("ADD %0, %0, %0" : "+r"(x));
  CHECK(x == 22);
  /* a clobber makes the compiler keep a live value elsewhere */
  int keep = va + 1;
  __asm__ volatile("ADDI R9, R0, 123" ::: "r9", "memory");
  CHECK(keep == 41);
  int t;
  __asm__("MOV_ME_NOT:\n\tADDI %0, R0, 77" : "=r"(t));
  CHECK(t == 77);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_atomics(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
static u32 w;
static unsigned char bytes[8] __attribute__((aligned(4)));
static unsigned short halves[4] __attribute__((aligned(4)));
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  w = 10;
  CHECK(__atomic_fetch_add(&w, 5, __ATOMIC_SEQ_CST) == 10 && w == 15);
  CHECK(__atomic_fetch_sub(&w, 3, __ATOMIC_RELAXED) == 15 && w == 12);
  CHECK(__atomic_exchange_n(&w, 99, __ATOMIC_ACQ_REL) == 12 && w == 99);
  CHECK(__atomic_fetch_and(&w, 0xF, __ATOMIC_SEQ_CST) == 99 && w == 3);
  CHECK(__atomic_fetch_or(&w, 0x30, __ATOMIC_SEQ_CST) == 3 && w == 0x33);
  CHECK(__atomic_fetch_xor(&w, 0xFF, __ATOMIC_SEQ_CST) == 0x33 && w == 0xCC);
  CHECK(__atomic_fetch_nand(&w, 0x0F, __ATOMIC_SEQ_CST) == 0xCC && w == ~0x0Cu);
  CHECK(__atomic_add_fetch(&w, 1, __ATOMIC_SEQ_CST) == ~0x0Cu + 1);
  {
    u32 e = ~0x0Cu + 1, d = 5;
    CHECK(__atomic_compare_exchange_n(&w, &e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && w == 5);
    e = 1;
    CHECK(!__atomic_compare_exchange_n(&w, &e, 9, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && e == 5 && w == 5);
  }
  __atomic_store_n(&w, 123, __ATOMIC_SEQ_CST);
  CHECK(__atomic_load_n(&w, __ATOMIC_SEQ_CST) == 123);
  __atomic_store_n(&w, 124, __ATOMIC_RELEASE);
  CHECK(__atomic_load_n(&w, __ATOMIC_ACQUIRE) == 124);
  /* partword operations touch only their own bytes (the CPU is big-endian) */
  for (int i = 0; i < 8; i++) bytes[i] = 0x10 + i;
  CHECK(__atomic_fetch_add(&bytes[1], 0xF5, __ATOMIC_SEQ_CST) == 0x11 && bytes[1] == 0x06);
  CHECK(__atomic_exchange_n(&bytes[3], 0xAA, __ATOMIC_SEQ_CST) == 0x13 && bytes[3] == 0xAA);
  CHECK(bytes[0] == 0x10 && bytes[2] == 0x12 && bytes[4] == 0x14);
  __atomic_store_n(&bytes[6], 0x77, __ATOMIC_SEQ_CST);
  CHECK(bytes[5] == 0x15 && bytes[6] == 0x77 && bytes[7] == 0x17);
  for (int i = 0; i < 4; i++) halves[i] = 0x1000 + i;
  CHECK(__atomic_fetch_or(&halves[1], 0x8000, __ATOMIC_SEQ_CST) == 0x1001 && halves[1] == 0x9001);
  CHECK(halves[0] == 0x1000 && halves[2] == 0x1002);
  {
    unsigned char e = 0x14, d = 0x55;
    CHECK(__atomic_compare_exchange_n(&bytes[4], &e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && bytes[4] == 0x55 && bytes[5] == 0x15);
  }
  __sync_synchronize();
  CHECK(__sync_fetch_and_add(&w, 1) == 124 && w == 125);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_float_hardware(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
static u32 bits(float f) { union { float f; u32 u; } x; x.f = f; return x.u; }
volatile float vf1 = 1.5f, vf2 = -2.25f, vzero = 0.0f;
volatile int vi = -7;
volatile unsigned vu = 3000000000u;
float arr[3] = {1.0f, 2.5f, -4.0f};
static float poly(float x) { return x * x * 3.0f + x - 1.0f; }
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  float a = vf1, b = vf2;
  CHECK(bits(a + b) == bits(-0.75f));
  CHECK(bits(a - b) == bits(3.75f));
  CHECK(bits(a * b) == bits(-3.375f));
  CHECK(bits(a / b) == 0xBF2AAAABu);
  CHECK(bits(-a) == bits(-1.5f) && bits(__builtin_fabsf(b)) == bits(2.25f));
  CHECK(bits(__builtin_sqrtf(vf1 * vf1 * 4.0f)) == bits(3.0f));
  CHECK(a < 2.0f && !(a < b) && a > b && a >= a && b <= a && a != b && a == 1.5f);
  float nan = vzero / vzero;
  CHECK(!(nan == nan) && nan != nan && !(nan < a) && !(nan > a) && !(nan <= a) && !(nan >= a));
  CHECK(__builtin_isnan(nan) && !__builtin_isnan(a));
  CHECK((int)b == -2 && (int)(a * 100.0f) == 150);
  CHECK((float)vi == -7.0f && bits((float)vi) == bits(-7.0f));
  CHECK((float)vu == 3000000000.0f && (unsigned)(float)vu == 3000000000u);
  CHECK(bits(poly(2.0f)) == bits(13.0f));
  CHECK(arr[0] + arr[1] + arr[2] == -0.5f);
  CHECK(bits(__builtin_fmaxf(a, b)) == bits(1.5f) && bits(__builtin_fminf(a, b)) == bits(-2.25f));
  CHECK(bits(__builtin_copysignf(a, b)) == bits(-1.5f));
  float sel = a > b ? a : b;
  CHECK(bits(sel) == bits(1.5f));
  CHECK(1.0f / vzero > 3.0e38f);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_float_arguments_and_return(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
__attribute__((noinline)) float addmul(float a, int n, float b, float c) { return a * (float)n + b * c; }
__attribute__((noinline)) float many(float a, float b, float c, float d, float e, float f, float g, float h, float i, float j) {
  return a + b + c + d + e + f + g + h + i * 10.0f + j * 100.0f;
}
struct V { float x, y; };
__attribute__((noinline)) struct V mkv(float x, float y) { struct V v = {x, y}; return v; }
__attribute__((noinline)) float dot(struct V a, struct V b) { return a.x * b.x + a.y * b.y; }
volatile float vf = 2.0f;
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  CHECK(addmul(vf, 3, 0.5f, 4.0f) == 8.0f);
  CHECK(many(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 36.0f + 90.0f + 1000.0f);
  struct V v = mkv(vf, 3.0f), w = mkv(4.0f, 5.0f);
  CHECK(dot(v, w) == 23.0f);
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt)

    def test_double_soft_float(self):
        rt = compiler_rt()
        if rt is None:
            self.skipTest("compiler-rt is not available (SRC32_COMPILER_RT)")
        src = r"""
typedef unsigned int u32;
typedef unsigned long long u64;
volatile u32 status = 0xDEADBEEF;
static u64 bits(double d) { union { double d; u64 u; } x; x.d = d; return x.u; }
volatile double vd1 = 1.5, vd2 = -2.25, vzero = 0.0;
volatile int vi = -7;
volatile float vf = 0.1f;
__attribute__((noinline)) double mix(int a, double b, int c, double d) { return a * b + c * d; }
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  double a = vd1, b = vd2;
  CHECK(bits(a + b) == 0xBFE8000000000000ull);
  CHECK(bits(a * b) == bits(-3.375) && bits(a - b) == bits(3.75));
  CHECK(bits(a / b) == 0xBFE5555555555555ull);
  CHECK(bits(-a) == 0xBFF8000000000000ull);
  CHECK(a > b && a >= b && b < a && a != b && a == 1.5 && !(a < b));
  CHECK((int)b == -2 && (double)vi == -7.0);
  CHECK(bits((double)vf) == 0x3FB99999A0000000ull);
  CHECK((float)a == 1.5f);
  CHECK(bits(mix(2, 1.5, 3, 0.25)) == bits(3.75));
  CHECK(bits((double)(long long)-5) == bits(-5.0) && (long long)(a * 1000.0) == 1500);
  status = 0;
  return 0;
}
"""
        for opt in ("-O1", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt, extra_sources=rt[0], cflags=rt[1])

    def test_debug_info_and_unwind_tables(self):
        tool = lambda n: str(Path(CLANG).with_name(n + (".exe" if CLANG.endswith(".exe") else "")))
        dump, sym = tool("llvm-dwarfdump"), tool("llvm-symbolizer")
        if not (os.path.exists(dump) and os.path.exists(sym)):
            self.skipTest("llvm-dwarfdump and llvm-symbolizer are not built")
        src = """typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
__attribute__((noinline)) int callee(int x) { return x * 3; }
__attribute__((noinline)) int caller(int a) {
  int b = callee(a) + 1;
  return b * a;
}
int main(void) {
  status = caller(2) == 14 ? 0 : 1;
  return 0;
}
"""
        prog = self.check(src, opt="-O1", cflags=["-g", "-funwind-tables"])
        addr = prog.symbol("caller")
        out = subprocess.run([dump, "--eh-frame", str(prog.elf)], capture_output=True, text=True).stdout
        # the CIE: code alignment 2, data alignment -4, return address column 31
        self.assertIn("Code alignment factor: 2", out)
        self.assertIn("Data alignment factor: -4", out)
        self.assertIn("Return address column: 31", out)
        self.assertIn("DW_CFA_def_cfa_offset: +8", out)
        self.assertIn("DW_CFA_offset: R31 -8", out)
        # the FDE of caller covers its address
        self.assertRegex(out, r"pc=%08x\.\.\." % addr)
        # a line table reaches the source lines
        for i in (2, 4, 5):
            res = subprocess.run([sym, "--obj=" + str(prog.elf), f"{addr + (0 if i == 4 else 8):#x}"],
                                 capture_output=True, text=True).stdout
            self.assertIn("prog.c:", res)
        res = subprocess.run([sym, "--obj=" + str(prog.elf), f"{addr:#x}"], capture_output=True, text=True).stdout
        self.assertIn("caller", res)
        self.assertRegex(res, r"prog\.c:[45]")
        verify = subprocess.run([dump, "--verify", str(prog.elf)], capture_output=True, text=True)
        self.assertEqual(verify.returncode, 0, verify.stdout + verify.stderr)

    def test_position_independent_code(self):
        other = RT / "pic_other.c"
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
extern int ext_counter;            /* defined in another unit */
extern int ext_add(int a, int b);
extern int (*ext_fn)(int, int);
extern const char ext_text[];
int pub_value = 100;
static int loc_value = 7;
static int loc_table[4] = {10, 20, 30, 40};
static int *loc_ptr = &loc_value;  /* an address in data: filled in by the linker here */
__attribute__((noinline)) static int local_fn(int x) { return x + loc_value; }
__attribute__((noinline)) int pub_fn(int x) { return x * 2; }
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  CHECK(ext_counter == 41);
  ext_counter++;
  CHECK(ext_counter == 42);
  CHECK(ext_add(3, 4) == 7);
  CHECK(ext_fn(5, 6) == 30);
  CHECK(ext_text[0] == 'p' && ext_text[2] == 'c');
  CHECK(pub_value == 100 && loc_value == 7);
  pub_value += loc_table[2];
  CHECK(pub_value == 130);
  CHECK(local_fn(1) == 8 && pub_fn(21) == 42);
  CHECK(*loc_ptr == 7);
  int (*fp)(int) = local_fn;
  CHECK(fp(3) == 10);
  const char *msg = "string literal";
  CHECK(msg[0] == 's' && msg[7] == 'l');
  /* a switch over more cases than a jump table needs */
  int r = 0;
  for (int i = 0; i < 8; i++) {
    switch (i) { case 0: r += 1; break; case 1: r += 2; break; case 2: r += 4; break; case 3: r += 8; break;
                 case 4: r += 16; break; case 5: r += 32; break; case 6: r += 64; break; default: r += 128; }
  }
  CHECK(r == 255);
  status = 0;
  return 0;
}
"""
        other.write_text(r"""
int ext_counter = 41;
int ext_add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
int (*ext_fn)(int, int) = mul;
const char ext_text[] = "pic";
""")
        script = Path(self.tmp.name) / "far_got.ld"
        # the GOT is 36 KiB away from the code, so only PC-relative addressing works
        script.write_text(
            "SECTIONS {\n  . = 0;\n  .text : { *(.text.start) *(.text .text.*) }\n"
            "  .rodata : { *(.rodata .rodata.*) }\n  .eh_frame : { *(.eh_frame) }\n"
            "  . = 0x9000;\n  .got : { *(.got) *(.got.plt) }\n"
            "  .data : { *(.data .data.*) }\n  .bss : { *(.bss .bss.*) *(COMMON) }\n}\n")
        for opt in ("-O0", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt, cflags=["-fPIC"], extra_sources=[other], script=script)

    def test_thread_local_storage(self):
        src = r"""
typedef unsigned int u32;
volatile u32 status = 0xDEADBEEF;
__thread int tv = 5;
__thread char tarr[16];
__thread int tz;
__thread short ts = -3;
static __thread unsigned tstatic = 0x01020304;
__attribute__((noinline)) int *addr_of_tz(void) { return &tz; }
int main(void) {
  int step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  CHECK(tv == 5 && ts == -3 && tz == 0 && tstatic == 0x01020304u);
  tv = 6; tz = 77; tarr[15] = 9; tstatic++;
  CHECK(tv == 6 && tz == 77 && tarr[15] == 9 && tarr[0] == 0 && tstatic == 0x01020305u);
  CHECK(addr_of_tz() == &tz && (char *)&tz != (char *)&tv);
  CHECK((char *)&tarr[1] - (char *)&tarr[0] == 1);
  status = 0;
  return 0;
}
"""
        script = Path(self.tmp.name) / "tls.ld"
        script.write_text(
            "SECTIONS {\n  . = 0;\n  .text : { *(.text.start) *(.text .text.*) }\n"
            "  .rodata : { *(.rodata .rodata.*) }\n  .data : { *(.data .data.*) }\n"
            "  .bss : { *(.bss .bss.*) *(COMMON) }\n  . = ALIGN(16);\n"
            "  .tdata : { __tls_base = .; *(.tdata .tdata.*) }\n  .tbss : { *(.tbss .tbss.*) }\n}\n")
        for opt in ("-O0", "-O2"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt, script=script)

    def test_thread_local_models_assemble(self):
        # initial exec and general dynamic need a dynamic linker to run; here
        # the code and the relocations they ask for are checked
        src = "__thread int x; extern __thread int y;\nint *fx(void) { return &x; }\nint fy(void) { return y; }\n"
        for model, reloc, shape in (("initial-exec", "R_SRC32_GOT_TPREL16", ["LD ", "ADD "]),
                                    ("global-dynamic", "R_SRC32_GOT_TLSGD16", ["ADDI ", "__tls_get_addr"]),
                                    ("local-exec", "R_SRC32_TPREL_HI16", ["LDIH ", "R30"])):
            with self.subTest(model=model):
                (Path(self.tmp.name) / "t.c").write_text(src)
                asm = subprocess.run([CLANG, "--target=src32", "-mcpu=cpt32", "-fPIC", f"-ftls-model={model}", "-O1",
                                      "-S", "-o", "-", str(Path(self.tmp.name) / "t.c")], capture_output=True, text=True)
                self.assertEqual(asm.returncode, 0, asm.stderr)
                for s in shape:
                    self.assertIn(s, asm.stdout)
                obj = subprocess.run([CLANG, "--target=src32", "-mcpu=cpt32", "-fPIC", f"-ftls-model={model}", "-O1",
                                      "-c", "-o", str(Path(self.tmp.name) / "t.o"), str(Path(self.tmp.name) / "t.c")],
                                     capture_output=True, text=True)
                self.assertEqual(obj.returncode, 0, obj.stderr)
                rel = subprocess.run([str(Path(CLANG).with_name("llvm-readelf" + (".exe" if CLANG.endswith(".exe") else ""))),
                                      "-r", str(Path(self.tmp.name) / "t.o")], capture_output=True, text=True).stdout
                self.assertIn(reloc, rel)

    def test_long_branches(self):
        # Conditional branches, loops and jumps over more than 32 KiB in one
        # function: the compiler inverts the condition and, when JMP does not
        # reach either, goes through a register (doc/spec_ABI.md 5.1). `.space`
        # is counted as one instruction, so the filler is real instructions.
        filler = 'asm volatile("' + "NOP\\n" * 9000 + '");'
        source = HARNESS.replace("int main", """
__attribute__((noinline)) u32 far(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h) {
  u32 sum = 0;
  for (u32 i = 0; i < a; i++) {
    if (i & 1) { sum += b; %s }
    else { sum += c ^ i; %s }
    if (i == 5) goto out;
    sum = sum * 3 + d - e + (f ^ g) + h;
    %s
  }
out:
  return sum + a + b + c + d + e + f + g + h;
}
static u32 t0(void) { return far(9, 2, 3, 4, 5, 6, 7, 8); }
static u32 t1(void) { return far(1, 2, 3, 4, 5, 6, 7, 8); }
static const Case cases[] = { {t0, %du}, {t1, %du} };
int main""" % (filler, filler, filler, self.far(9), self.far(1)))
        for opt in ("-O0", "-O2"):
            with self.subTest(opt=opt):
                self.assertIsNone(Program(self, source, opt=opt).run(frames=6))

    @staticmethod
    def far(a, b=2, c=3, d=4, e=5, f=6, g=7, h=8):
        total = 0
        for i in range(a):
            total += b if i & 1 else c ^ i
            if i == 5:
                break
            total = (total * 3 + d - e + (f ^ g) + h) & M32
        return (total + a + b + c + d + e + f + g + h) & M32

    def test_kernel_builtins(self):
        # What Linux needs from the compiler: the return address, the stack
        # pointer as a global register variable, asm goto, the "`" statement
        # separator, and dynamic allocas next to callee-saved registers,
        # spills and stack arguments.
        source = HARNESS.replace("int main", r"""
register unsigned long cur_sp asm("r28");
extern char after1[], after2[];
static __attribute__((noinline)) u32 ra(void) { return (u32)__builtin_return_address(0); }
static __attribute__((noinline)) u32 id(u32 x) { asm volatile("" : "+r"(x)); return x; }
static __attribute__((noinline)) u32 ra_after_call(void) {
  u32 x = id(1); return (u32)__builtin_return_address(0) + x - 1;
}
static u32 t0(void) {
  u32 r; void *fn = ra;
  asm volatile("JALR %1\n.globl after1\nafter1: ADD %0, R1, R0" : "=r"(r) : "r"(fn)
    : "r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","r13","r14","r15","r16","r17","r18","r19","r20","r31","memory");
  return r == (u32)after1;
}
static u32 t1(void) {
  u32 r; void *fn = ra_after_call;
  asm volatile("JALR %1\n.globl after2\nafter2: ADD %0, R1, R0" : "=r"(r) : "r"(fn)
    : "r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","r13","r14","r15","r16","r17","r18","r19","r20","r31","memory");
  return r == (u32)after2;
}
static u32 t2(void) {
  u32 local, sp; asm volatile("ADD %0, R28, R0" : "=r"(sp)); local = cur_sp; return local == sp;
}
static __attribute__((noinline)) u32 jump(u32 x) {
  asm goto("BEQ %0, R0, %l[zero]" : : "r"(x) : : zero);
  return 10;
zero:
  return 20;
}
static u32 t3(void) { return jump(0) * 100 + jump(1); }
static u32 t4(void) { u32 r; asm("ADDI %0, R0, 5` ADDI %0, %0, 6" : "=r"(r)); return r; }
static __attribute__((noinline)) void fill(volatile char *p, u32 n, u32 v) { while (n--) *p++ = v; }
static __attribute__((noinline)) u32 dyn(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h, u32 i, u32 j) {
  volatile u32 keep[40]; u32 sum = 0;
  for (u32 k = 0; k < 40; k++) keep[k] = k * a;
  for (u32 n = 1; n < 5; n++) {
    char *p = __builtin_alloca(n * 12);
    fill(p, n * 12, 0xEE);
    sum += id(b) + id(c) * d + e * f + g * h + i * j + (u32)(unsigned char)p[n * 12 - 1];
  }
  for (u32 k = 0; k < 40; k++) sum += keep[k];
  return sum + a + b + c + d + e + f + g + h + i * 1000 + j;
}
static u32 t5(void) {
  register u32 s0 asm("r21") = 77, s6 asm("r27") = 99;
  asm volatile("" : "+r"(s0), "+r"(s6));
  u32 r = dyn(1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
  asm volatile("" : "+r"(s0), "+r"(s6));
  return r + s0 * 100000 + s6 * 10000000;
}
static const Case cases[] = { {t0, 1}, {t1, 1}, {t2, 1}, {t3, 2010}, {t4, 11}, {t5, %du} };
int main""" .replace("%du", str((4 * (2 + 12 + 30 + 56 + 90 + 0xEE) + sum(range(40)) + 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8
                                  + 9000 + 10 + 7700000 + 990000000) & M32) + "u"))
        for opt in ("-O0", "-O1", "-O2", "-Os"):
            with self.subTest(opt=opt):
                self.assertIsNone(Program(self, source, opt=opt).run())

    def test_hello_return(self):
        self.check("volatile unsigned status = 5; int main(void) { status = 0; return 0; }", opt="-O0")

    def test_integer_arithmetic_o0(self):
        self.check_cases(int_cases()[::4], "int", "-O0")

    def test_integer_arithmetic_o1(self):
        self.check_cases(int_cases(), "int", "-O1")

    def test_integer_arithmetic_o2(self):
        self.check_cases(int_cases()[1::3], "int", "-O2")

    def test_64_bit_arithmetic(self):
        self.check_cases(long_cases(), "long", "-O1")


if __name__ == "__main__":
    unittest.main()
