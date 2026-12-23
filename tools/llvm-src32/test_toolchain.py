"""Behavioral regressions. Requires llvmlite, Clang and native src32_testbench.

Run: python -m unittest discover -s tools/llvm-src32 -p 'test_*.py' -v
CLANG and SRC32_TESTBENCH override executable discovery. No BIOS or host disk
configuration is inherited: execution uses an isolated working directory.
"""
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LAYOUT = 'target datalayout = "E-m:m-p:32:32-i8:8:32-i16:16:32-i64:64-n32-S64"\n'
TRIPLE = 'target triple = "mips-unknown-none"\n'


class ToolchainTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.clang = os.environ.get('CLANG') or shutil.which('clang')
        if not cls.clang:
            candidate = Path('C:/Program Files/AMD/ROCm/6.4/bin/clang.exe')
            if candidate.is_file():
                cls.clang = str(candidate)
        if not cls.clang:
            raise RuntimeError('Install Clang or set CLANG to its executable')
        suffix = '.exe' if os.name == 'nt' else ''
        cls.harness = Path(os.environ.get(
            'SRC32_TESTBENCH', str(ROOT / 'target/debug' / ('src32_testbench' + suffix))))
        if not cls.harness.is_file():
            raise RuntimeError('Build cargo build --bin src32_testbench or set SRC32_TESTBENCH')

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='llvm-src32-')
        self.addCleanup(self.temp.cleanup)
        self.work = Path(self.temp.name)

    def driver(self, *args, success=True):
        result = subprocess.run(
            [sys.executable, str(HERE / 'driver.py'), '--clang', self.clang,
             *map(str, args)], cwd=self.work, capture_output=True, text=True,
            encoding='utf-8', errors='replace', timeout=120)
        output = result.stdout + result.stderr
        if success:
            self.assertEqual(result.returncode, 0, output)
        else:
            self.assertNotEqual(result.returncode, 0, output)
            self.assertNotIn('Traceback (most recent call last)', output)
        return result

    def execute(self, image, expected, cpu='scalar'):
        result = subprocess.run(
            [str(self.harness), str(image), str(expected), '--cpu', cpu],
            cwd=self.work, capture_output=True, text=True, encoding='utf-8',
            errors='replace', timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('PASS:', result.stdout)

    def ir(self, text, name='case.ll'):
        path = self.work / name
        path.write_text(LAYOUT + TRIPLE + text, encoding='utf-8')
        return path

    def test_dispatch_schedule(self):
        # --dispatch-width only adds DIS and reorders: the same results on the
        # dispatch CPU and on one that runs DIS as NOP, also with relocated code
        # (--pie links twice and compares, so both links must schedule alike).
        source = self.work / 'dispatch.c'
        source.write_text(
            'unsigned data[64]; unsigned *cursor = data;\n'
            'static unsigned mix(unsigned a, unsigned b) { return a * 31u + (b >> 3); }\n'
            'unsigned (*volatile op)(unsigned, unsigned) = mix;\n'
            'int main(void) {\n'
            '  unsigned sum = 0;\n'
            '  for (unsigned i = 0; i < 64; i++) cursor[i] = i * 2654435761u;\n'
            '  for (unsigned i = 0; i < 64; i++) sum = op(sum, data[i]) + data[63 - i] % 7;\n'
            '  return sum & 0x7fff;\n'
            '}\n', encoding='utf-8')
        expected = 0
        values = [i * 2654435761 & 0xFFFFFFFF for i in range(64)]
        for i in range(64):
            expected = (expected * 31 + (values[i] >> 3) + values[63 - i] % 7) & 0xFFFFFFFF
        expected &= 0x7FFF
        for opt in ('-O0', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / 'dispatch.bin'
                self.driver(source, opt, '--dispatch-width', '2', '-o', image)
                for cpu in ('dispatch', 'scalar'):
                    self.execute(image, expected, cpu)
                assembly = self.work / 'dispatch.a'
                self.driver(source, opt, '--dispatch-width', '2', '-S', '-o', assembly)
                self.assertIn('    DIS 2', assembly.read_text(encoding='utf-8'))
                for kind in (('--wax3', '--pie'), ('--wax4',)):
                    self.driver(source, opt, *kind, '--dispatch-width', '2', '-o', self.work / 'dispatch.wax')

    def test_compile_only_frontend_layout(self):
        # ROCm Clang has the MIPS frontend but no MIPS codegen options such as
        # -mips-ssection-threshold (implicitly requested by -G0). Exercise the
        # real frontend and then execute its IR through our own backend.
        for suffix in ('.c', '.cpp'):
            source = self.work / ('layout' + suffix)
            source.write_text('''#include <stdint.h>
volatile uint32_t value = 0x12345678;
#ifdef __cplusplus
extern "C"
#endif
int main(void) {
    volatile unsigned char *bytes = (volatile unsigned char *)&value;
    if (sizeof(void *) != 4 || sizeof(long) != 4) return 1;
    if (bytes[0] != 0x12 || bytes[3] != 0x78) return 2;
    value += 1;
    return bytes[3] == 0x79 ? 42 : 3;
}
''', encoding='utf-8')
            for opt in ('-O0', '-O1', '-O2'):
                with self.subTest(language=suffix, optimization=opt):
                    ir = self.work / 'layout.ll'
                    image = self.work / 'layout.wax'
                    self.driver(source, '-c', opt, '-o', ir)
                    self.assertIn('target triple = "mips-unknown-none"',
                                  ir.read_text(encoding='utf-8'))
                    self.driver(ir, '-o', image)
                    self.execute(image, 42)

    def test_multifile_c_project(self):
        sources = [HERE / 'examples/conformance' / name
                   for name in ('main.c', 'operations.c', 'integers.c', 'wide.c')]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(*sources, opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        self.execute(image, 42, cpu)

    def test_string_runtime_boundaries(self):
        # Calls stay external (-ffreestanding): exercise the linked runtime,
        # with all source/destination alignments and sentinel bytes at both ends.
        source = self.work / 'memory.c'
        source.write_text(r'''
#include <string.h>
#include <stdint.h>
static unsigned char a[80] __attribute__((aligned(4)));
static unsigned char b[80] __attribute__((aligned(4)));
static const unsigned lengths[] = {0,1,3,4,5,7,8,15,16,31,32,33,63};
int main(void) {
    for (unsigned s=0; s<4; ++s) for (unsigned d=0; d<4; ++d)
    for (unsigned k=0; k<sizeof lengths/sizeof lengths[0]; ++k) {
        unsigned n=lengths[k];
        for (unsigned i=0; i<80; ++i) { a[i]=(unsigned char)(i*37); b[i]=0xCC; }
        if (memcpy(b+4+d,a+4+s,n) != b+4+d) return 1;
        for (unsigned i=0; i<80; ++i)
            if (b[i] != (i>=4+d && i<4+d+n ? a[i-d+s] : 0xCC)) return 2;
        if (memset(b+4+d,0x1234AB,n) != b+4+d) return 3;
        for (unsigned i=0; i<80; ++i)
            if (b[i] != (i>=4+d && i<4+d+n ? 0xAB : 0xCC)) return 4;
    }
    for (unsigned delta=0; delta<8; ++delta) for (unsigned back=0; back<2; ++back) {
        for (unsigned i=0; i<80; ++i) a[i]=b[i]=(unsigned char)(i*37);
        unsigned s=back ? 4 : 4+delta, d=back ? 4+delta : 4;
        if (memmove(b+d,b+s,63) != b+d) return 5;
        for (unsigned i=0; i<80; ++i)
            if (b[i] != (i>=d && i<d+63 ? a[i-d+s] : a[i])) return 6;
    }
    if (memcmp("ab", "ac", 2)>=0 || memcmp("ac", "ab", 2)<=0 ||
        memcmp("a", "a", 2) || memcmp("a", "b", 0) || strlen("hello")!=5) return 7;
    return 42;
}
''', encoding='utf-8')
        for opt in ('-O0', '-O1', '-O2'):
            image = self.work / (opt[1:] + '.wax')
            self.driver(source, opt, '-o', image)
            for cpu in ('scalar', 'pipeline'):
                with self.subTest(optimization=opt, cpu=cpu):
                    result = subprocess.run(
                        [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '120'],
                        cwd=self.work, capture_output=True, text=True, timeout=120)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_backslash_bytes_in_constants(self):
        # LLVM prints a 0x5C byte inside c"..." as \\ (every other escape is
        # \XX); byte arrays and string literals that hold one must compile.
        source = self.work / 'backslash.c'
        source.write_text(r'''#include <stdint.h>
static const uint8_t bytes[6] = {1, 0x5C, 0x5C, 0x22, 0x5C, 2};
static const char path[] = "C:\\dir\\\"x\"\\";
int main(void) {
  uint32_t sum = 0;
  for (int i = 0; i < 6; ++i) sum = sum * 3 + bytes[i];
  if (sum != 1u * 243 + 92 * 81 + 92 * 27 + 34 * 9 + 92 * 3 + 2) return 1;
  if (sizeof path != 12 || path[2] != 0x5C || path[6] != 0x5C || path[7] != '"'
      || path[10] != 0x5C || path[11] != 0) return 2;
  return 42;
}
''', encoding='utf-8')
        image = self.work / 'backslash.wax'
        for opt in ('-O0', '-O2'):
            with self.subTest(optimization=opt):
                self.driver(source, opt, '-o', image)
                self.execute(image, 42)

    def test_unsigned_multiply_overflow_and_three_way_compare(self):
        # Keep operands dynamic so Clang cannot constant-fold the boundaries.
        source = self.work / 'overflow.c'
        source.write_text('''
static volatile unsigned pairs[][2] = {
    {0, 0xffffffffu}, {0xffffffffu, 0}, {0xffffffffu, 1},
    {0x80000000u, 2}, {0x10000u, 0x10000u},
    {0x7fffffffu, 2}, {0xffffffffu, 0xffffffffu}};
static int cmp(int a, int b) { return (a > b) - (a < b); }
int main(void) {
    for (unsigned i=0; i<7; ++i) {
        unsigned a=pairs[i][0], b=pairs[i][1], product;
        unsigned long long full=(unsigned long long)a*b;
        int overflow=__builtin_mul_overflow(a,b,&product);
        if (product != (unsigned)full || overflow != (full > 0xffffffffu)) return 100+i;
    }
    if(cmp(-2147483647-1,2147483647)!=-1 || cmp(1,-1)!=1 || cmp(-1,-1)!=0) return 110;
    return 42;
}
''', encoding='utf-8')
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / 'overflow.wax'
                self.driver(source, opt, '-o', image)
                self.execute(image, 42)
                self.execute(image, 42, 'pipeline')

    def test_rustc_intrinsics_and_constants(self):
        # The lowerings rustc's IR needs (tools/llvm-src32/cargo_src32.py), as plain
        # IR so they are checked without a Rust toolchain: overflow intrinsics in
        # narrow and 64-bit widths, three-way compares with i8 results,
        # saturating float-to-int casts, is.constant, noalias scope declarations,
        # the empty inline-asm barrier, llvm.trap and undef padding in constants.
        source = self.ir('''
@pad = constant { i8, [3 x i8], i32 } { i8 7, [3 x i8] undef, i32 9 }
define i32 @main() {
entry:
  call void @llvm.experimental.noalias.scope.decl(metadata !0)
  call void asm sideeffect "", "r,~{memory}"(ptr @pad)
  %s8 = call { i8, i1 } @llvm.sadd.with.overflow.i8(i8 100, i8 28)
  %s8v = extractvalue { i8, i1 } %s8, 0
  %s8o = extractvalue { i8, i1 } %s8, 1
  %c1a = icmp eq i8 %s8v, -128
  %c1 = and i1 %c1a, %s8o
  %u64 = call { i64, i1 } @llvm.usub.with.overflow.i64(i64 4294967296, i64 1)
  %u64v = extractvalue { i64, i1 } %u64, 0
  %u64o = extractvalue { i64, i1 } %u64, 1
  %c2a = icmp eq i64 %u64v, 4294967295
  %c2b = xor i1 %u64o, true
  %c2 = and i1 %c2a, %c2b
  %b64 = call { i64, i1 } @llvm.usub.with.overflow.i64(i64 5, i64 6)
  %c3 = extractvalue { i64, i1 } %b64, 1
  %a64 = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 9223372036854775807, i64 1)
  %c4 = extractvalue { i64, i1 } %a64, 1
  %m32 = call { i32, i1 } @llvm.smul.with.overflow.i32(i32 -46341, i32 46341)
  %c5 = extractvalue { i32, i1 } %m32, 1
  %m16 = call { i16, i1 } @llvm.umul.with.overflow.i16(i16 255, i16 257)
  %m16v = extractvalue { i16, i1 } %m16, 0
  %m16o = extractvalue { i16, i1 } %m16, 1
  %c6a = icmp eq i16 %m16v, -1
  %c6b = xor i1 %m16o, true
  %c6 = and i1 %c6a, %c6b
  %cmp1 = call i8 @llvm.scmp.i8.i64(i64 -1, i64 1)
  %cmp2 = call i8 @llvm.ucmp.i8.i64(i64 -1, i64 1)
  %cmp3 = call i8 @llvm.scmp.i8.i16(i16 -3, i16 5)
  %cmp4 = call i8 @llvm.ucmp.i8.i64(i64 8589934593, i64 8589934594)
  %c7a = icmp eq i8 %cmp1, -1
  %c7b = icmp eq i8 %cmp2, 1
  %c7c = icmp eq i8 %cmp3, -1
  %c7d = icmp eq i8 %cmp4, -1
  %c7ab = and i1 %c7a, %c7b
  %c7cd = and i1 %c7c, %c7d
  %c7 = and i1 %c7ab, %c7cd
  %f1 = call i8 @llvm.fptosi.sat.i8.f32(float 1.000000e+03)
  %f2 = call i32 @llvm.fptoui.sat.i32.f64(double -5.000000e+00)
  %f3 = call i64 @llvm.fptosi.sat.i64.f64(double 0x7FF8000000000000)
  %f4 = call i32 @llvm.fptosi.sat.i32.f32(float -7.500000e+00)
  %c8a = icmp eq i8 %f1, 127
  %c8b = icmp eq i32 %f2, 0
  %c8c = icmp eq i64 %f3, 0
  %c8d = icmp eq i32 %f4, -7
  %c8ab = and i1 %c8a, %c8b
  %c8cd = and i1 %c8c, %c8d
  %c8 = and i1 %c8ab, %c8cd
  %k = call i1 @llvm.is.constant.i32(i32 3)
  %c9 = xor i1 %k, true
  %byte = load i8, ptr @pad
  %field = getelementptr { i8, [3 x i8], i32 }, ptr @pad, i32 0, i32 2
  %word = load i32, ptr %field
  %c10a = icmp eq i8 %byte, 7
  %c10b = icmp eq i32 %word, 9
  %c10 = and i1 %c10a, %c10b
  %all1 = and i1 %c1, %c2
  %all2 = and i1 %all1, %c3
  %all3 = and i1 %all2, %c4
  %all4 = and i1 %all3, %c5
  %all5 = and i1 %all4, %c6
  %all6 = and i1 %all5, %c7
  %all7 = and i1 %all6, %c8
  %all8 = and i1 %all7, %c9
  %all9 = and i1 %all8, %c10
  %r3 = call i3 @llvm.bitreverse.i3(i3 1)
  %c11a = icmp eq i3 %r3, -4
  %r32 = call i32 @llvm.bitreverse.i32(i32 3)
  %c11b = icmp eq i32 %r32, -1073741824
  %r64 = call i64 @llvm.bitreverse.i64(i64 1)
  %c11c = icmp eq i64 %r64, -9223372036854775808
  %c11ab = and i1 %c11a, %c11b
  %c11 = and i1 %c11ab, %c11c
  %all = and i1 %all9, %c11
  br i1 %all, label %ok, label %bad
ok:
  ret i32 42
bad:
  %code = select i1 %c1, i32 101, i32 100
  ret i32 %code
never:
  call void @llvm.trap()
  unreachable
}
declare void @llvm.experimental.noalias.scope.decl(metadata)
declare { i8, i1 } @llvm.sadd.with.overflow.i8(i8, i8)
declare { i64, i1 } @llvm.usub.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)
declare { i32, i1 } @llvm.smul.with.overflow.i32(i32, i32)
declare { i16, i1 } @llvm.umul.with.overflow.i16(i16, i16)
declare i8 @llvm.scmp.i8.i64(i64, i64)
declare i8 @llvm.ucmp.i8.i64(i64, i64)
declare i8 @llvm.scmp.i8.i16(i16, i16)
declare i8 @llvm.fptosi.sat.i8.f32(float)
declare i32 @llvm.fptoui.sat.i32.f64(double)
declare i64 @llvm.fptosi.sat.i64.f64(double)
declare i32 @llvm.fptosi.sat.i32.f32(float)
declare i1 @llvm.is.constant.i32(i32)
declare void @llvm.trap()
!0 = !{!1}
!1 = distinct !{!1, !2}
!2 = distinct !{!2}
''')
        image = self.work / 'rustc.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')
        # Inline assembly other than the empty barrier stays an error.
        source = self.ir('''
define i32 @main() {
  call void asm sideeffect "nop", ""()
  ret i32 0
}
''', name='asm.ll')
        result = self.driver(source, '-o', self.work / 'asm.wax', success=False)
        self.assertIn('inline assembly is unsupported', result.stderr)

    def test_constant_pointer_arithmetic(self):
        source = self.ir('''
@data = global [4 x i8] c"abc\\00"
@address = global i32 add (i32 ptrtoint (ptr @data to i32), i32 2)
@distance = global i32 sub (i32 ptrtoint (ptr @data to i32), i32 ptrtoint (ptr getelementptr ([4 x i8], ptr @data, i32 0, i32 2) to i32))
define i32 @main() {
  %p = load i32, ptr @address
  %ptr = inttoptr i32 %p to ptr
  %byte = load i8, ptr %ptr
  %d = load i32, ptr @distance
  %ok1 = icmp eq i8 %byte, 99
  %ok2 = icmp eq i32 %d, -2
  %ok = and i1 %ok1, %ok2
  %result = select i1 %ok, i32 42, i32 100
  ret i32 %result
}
''')
        image = self.work / 'constant.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)

    def test_three_way_compare_intrinsics(self):
        functions, checks = [], []
        for index, (a, b) in enumerate(((0, 0), (0, 1), (1, 0),
                                      (0x80000000, 0x7fffffff), (0xffffffff, 0))):
            for kind in ('scmp', 'ucmp'):
                signed = lambda n: n - 0x100000000 if n & 0x80000000 else n
                x, y = (signed(a), signed(b)) if kind == 'scmp' else (a, b)
                expected = (x > y) - (x < y)
                name = f'{kind}_{index}'
                functions.append(f'''define i32 @{name}(i32 %a, i32 %b) {{
  %r = call i32 @llvm.{kind}.i32.i32(i32 %a, i32 %b)
  ret i32 %r
}}''')
                checks.append(f'''  %v{len(checks)} = call i32 @{name}(i32 {a}, i32 {b})
  %ok{len(checks)} = icmp eq i32 %v{len(checks)}, {expected}''')
        main = '\n'.join(checks)
        main += '\n  %sum0 = and i1 %ok0, %ok1\n'
        for i in range(2, len(checks)):
            main += f'  %sum{i-1} = and i1 %sum{i-2}, %ok{i}\n'
        main += f'  %result = select i1 %sum{len(checks)-2}, i32 42, i32 100\n  ret i32 %result\n'
        source = self.ir('declare i32 @llvm.scmp.i32.i32(i32, i32)\n'
                         'declare i32 @llvm.ucmp.i32.i32(i32, i32)\n' +
                         '\n'.join(functions) + '\ndefine i32 @main() {\n' + main + '}\n')
        image = self.work / 'compare.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')

    def test_unsigned_saturating_subtraction(self):
        # Direct IR prevents Clang folding constants or replacing the intrinsic.
        # Include non-C widths, the unsigned sign boundary, and both i64 words.
        declarations, functions, checks = [], [], []
        index = 0
        for bits in (1, 7, 8, 16, 31, 32, 64):
            ty = f'i{bits}'
            maximum, sign = (1 << bits) - 1, 1 << (bits - 1)
            pairs = [(0, 0), (0, 1), (1, 0), (1, 1),
                     (maximum, maximum), (maximum, 0), (maximum, 1),
                     (0, maximum), (sign, sign - 1), (sign - 1, sign)]
            if bits == 64:
                pairs += [(0x100000000, 1), (0xffffffff, 0x100000000),
                          (0x200000000, 0x100000001),
                          (0x100000001, 0x100000002),
                          (0xffffffffffffffff, 0xffffffff)]
            declarations.append(f'declare {ty} @llvm.usub.sat.{ty}({ty}, {ty})')
            functions.append(f'''define {ty} @sub{bits}({ty} %a, {ty} %b) {{
  %r = call {ty} @llvm.usub.sat.{ty}({ty} %a, {ty} %b)
  ret {ty} %r
}}''')
            for a, b in pairs:
                checks += [f'  %r{index} = call {ty} @sub{bits}({ty} {a}, {ty} {b})',
                           f'  %ok{index} = icmp eq {ty} %r{index}, {max(a - b, 0)}',
                           f'  %all{index} = and i1 %ok{index}, ' +
                           ('true' if index == 0 else f'%all{index - 1}')]
                index += 1
        source = self.ir('\n'.join(declarations + functions) + '\n' +
                         'define i32 @main() {\n' + '\n'.join(checks) +
                         f'\n  %result = select i1 %all{index - 1}, i32 42, i32 1\n'
                         '  ret i32 %result\n}\n')
        image = self.work / 'usub-sat.wax'
        self.driver(source, '-o', image)
        for cpu in ('scalar', 'pipeline'):
            self.execute(image, 42, cpu)

    def test_funnel_shift_wide_multiply_overflow_and_unsigned_saturating_add(self):
        # Intrinsics that optimized Newlib and BusyBox code reaches (doc/spec_pkcl.md §8).
        declarations = ['declare i32 @llvm.fshl.i32(i32, i32, i32)', 'declare i32 @llvm.fshr.i32(i32, i32, i32)',
                        'declare i64 @llvm.fshl.i64(i64, i64, i64)', 'declare i64 @llvm.fshr.i64(i64, i64, i64)',
                        'declare { i64, i1 } @llvm.umul.with.overflow.i64(i64, i64)',
                        'declare i32 @llvm.uadd.sat.i32(i32, i32)', 'declare i8 @llvm.uadd.sat.i8(i8, i8)']
        functions = ["""define i32 @fshl32(i32 %a, i32 %b, i32 %s) {
  %r = call i32 @llvm.fshl.i32(i32 %a, i32 %b, i32 %s)
  ret i32 %r
}""", """define i32 @fshr32(i32 %a, i32 %b, i32 %s) {
  %r = call i32 @llvm.fshr.i32(i32 %a, i32 %b, i32 %s)
  ret i32 %r
}""", """define i32 @uadd32(i32 %a, i32 %b) {
  %r = call i32 @llvm.uadd.sat.i32(i32 %a, i32 %b)
  ret i32 %r
}""", """define i8 @uadd8(i8 %a, i8 %b) {
  %r = call i8 @llvm.uadd.sat.i8(i8 %a, i8 %b)
  ret i8 %r
}""", """define i64 @mulo(i64 %a, i64 %b, ptr %flag) {
  %r = call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %a, i64 %b)
  %o = extractvalue { i64, i1 } %r, 1
  %z = zext i1 %o to i8
  store i8 %z, ptr %flag
  %v = extractvalue { i64, i1 } %r, 0
  ret i64 %v
}"""]
        checks, index = [], 0

        def check(call, ty, expected):
            nonlocal index
            checks.extend([f'  %r{index} = {call}', f'  %ok{index} = icmp eq {ty} %r{index}, {expected}',
                           f'  %all{index} = and i1 %ok{index}, ' + ('true' if index == 0 else f'%all{index - 1}')])
            index += 1

        mask32, mask64 = 0xffffffff, 0xffffffffffffffff
        for a, b in ((0x12345678, 0x9abcdef0), (0x80000001, 0x7fffffff)):
            for s in (0, 1, 7, 31, 32, 33):
                n = s % 32
                left = ((a << n) | (b >> (32 - n))) & mask32 if n else a
                right = ((a << (32 - n)) | (b >> n)) & mask32 if n else b
                check(f'call i32 @fshl32(i32 {a}, i32 {b}, i32 {s})', 'i32', left)
                check(f'call i32 @fshr32(i32 {a}, i32 {b}, i32 {s})', 'i32', right)
        for a, b in ((0, 0), (1, 2), (mask32, 1), (mask32, mask32), (0x7fffffff, 0x7fffffff), (0x80000000, 0x80000000)):
            check(f'call i32 @uadd32(i32 {a}, i32 {b})', 'i32', min(a + b, mask32))
        for a, b in ((0, 0), (100, 100), (200, 55), (200, 56), (255, 255)):
            check(f'call i8 @uadd8(i8 {a}, i8 {b})', 'i8', min(a + b, 255))
        # The 64-bit funnel shift needs a constant amount.
        wide = 0x0123456789abcdef, 0xfedcba9876543210
        for s in (1, 5, 31, 32, 33, 63):
            left = ((wide[0] << s) | (wide[1] >> (64 - s))) & mask64
            right = ((wide[0] << (64 - s)) | (wide[1] >> s)) & mask64
            check(f'call i64 @llvm.fshl.i64(i64 {wide[0]}, i64 {wide[1]}, i64 {s})', 'i64', left)
            check(f'call i64 @llvm.fshr.i64(i64 {wide[0]}, i64 {wide[1]}, i64 {s})', 'i64', right)
        for a, b in ((0, 0), (1, 1), (0xffffffff, 0xffffffff), (0x100000000, 0xffffffff), (0x100000000, 0x100000000),
                     (0x10000, 0x100000000), (0xffffffff, 0x100000001), (0x7fffffffffffffff, 2), (mask64, 1),
                     (1 << 63, 2), (0x123456789, 0x1fffffff), (3, 0x5555555555555555), (3, 0x5555555555555556)):
            product = a * b
            check(f'call i64 @mulo(i64 {a}, i64 {b}, ptr %flag)', 'i64', product & mask64)
            checks.extend([f'  %fl{index} = load i8, ptr %flag', f'  %fok{index} = icmp eq i8 %fl{index}, {int(product > mask64)}',
                           f'  %all{index} = and i1 %fok{index}, %all{index - 1}'])
            index += 1
        source = self.ir('\n'.join(declarations + functions) + '\n' +
                         'define i32 @main() {\n  %flag = alloca i8\n' + '\n'.join(checks) +
                         f'\n  %result = select i1 %all{index - 1}, i32 42, i32 1\n  ret i32 %result\n}}\n')
        image = self.work / 'intrinsics.wax'
        self.driver(source, '-o', image)
        for cpu in ('scalar', 'pipeline'):
            self.execute(image, 42, cpu)

    def test_softfloat_c_example(self):
        example = ROOT / 'examples/softfloat-c'
        library = example / 'vendor/softfloat/source'
        sources = sorted(library.rglob('*.c'))
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(example / 'main.c', *sources,
                            ROOT / 'sdk/cpt32/src/pcg.c',
                            '-I', example / 'port', '-I', library / 'include',
                            '-I', library / '8086', '-I', ROOT / 'sdk/cpt32/include',
                            '-DINLINE_LEVEL=0', '-DSOFTFLOAT_ROUND_ODD', opt, '-o', image)
                for cpu in ('scalar', 'pipeline'):
                    self.execute(image, 42, cpu)

    def run_c(self, source, expected=42, opts=('-O0', '-O1', '-O2'), cpus=('scalar', 'pipeline'),
              frames=None, name='case', flags=()):
        """Compile C text at each optimization level and run it on each CPU."""
        path = self.work / (name + '.c')
        path.write_text(source, encoding='utf-8')
        for opt in opts:
            image = self.work / (name + opt[1:] + '.wax')
            self.driver(path, opt, *flags, '-o', image)
            for cpu in cpus:
                with self.subTest(optimization=opt, cpu=cpu):
                    if frames is None:
                        self.execute(image, expected, cpu)
                        continue
                    result = subprocess.run(
                        [str(self.harness), str(image), str(expected), '--cpu', cpu, '--frames', str(frames)],
                        cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                        errors='replace', timeout=300)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn('PASS:', result.stdout)

    def test_variadic_functions_and_printf_style_calls(self):
        # va_list is MIPS o32's char pointer: extra arguments follow the named
        # ones on the stack, 8-byte types at 8-byte alignment.
        self.run_c(r"""
#include <stdarg.h>
#include <stdint.h>
static char *digits(char *out, uint64_t v, unsigned base) {
    char tmp[24]; int n = 0;
    do { tmp[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
    while (n) *out++ = tmp[--n];
    return out;
}
static int vformat(char *out, const char *fmt, va_list ap) {
    char *start = out;
    for (; *fmt; ++fmt) {
        if (*fmt != '%') { *out++ = *fmt; continue; }
        int wide = 0;
        ++fmt;
        while (*fmt == 'l') { wide++; ++fmt; }
        switch (*fmt) {
        case 'd': {
            int64_t v = wide ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) { *out++ = '-'; v = -v; }
            out = digits(out, (uint64_t)v, 10);
            break; }
        case 'u': out = digits(out, wide ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10); break;
        case 'x': out = digits(out, wide ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16); break;
        case 'c': *out++ = (char)va_arg(ap, int); break;
        case 's': for (const char *t = va_arg(ap, const char *); *t; ) *out++ = *t++; break;
        case 'f': {
            double d = va_arg(ap, double);
            if (d < 0) { *out++ = '-'; d = -d; }
            int64_t whole = (int64_t)d;
            int milli = (int)((d - (double)whole) * 1000.0 + 0.5);
            if (milli == 1000) { ++whole; milli = 0; }
            out = digits(out, (uint64_t)whole, 10);
            *out++ = '.';
            *out++ = (char)('0' + milli / 100); *out++ = (char)('0' + milli / 10 % 10); *out++ = (char)('0' + milli % 10);
            break; }
        default: *out++ = *fmt; break;
        }
    }
    *out = 0;
    return (int)(out - start);
}
static int format(char *out, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vformat(out, fmt, ap);
    va_end(ap);
    return n;
}
static int same(const char *a, const char *b) { while (*a && *a == *b) { ++a; ++b; } return *a == *b; }
static int sum(int n, ...) { va_list ap; va_start(ap, n); int s = 0; while (n--) s += va_arg(ap, int); va_end(ap); return s; }
static long long second_wide(int n, ...) {
    va_list ap; va_start(ap, n);
    int a = va_arg(ap, int); long long w = va_arg(ap, long long); int b = va_arg(ap, int);
    va_end(ap); return w + a + b;
}
struct S { int a, b, c; };
static int third(int n, ...) { va_list ap; va_start(ap, n); struct S s = va_arg(ap, struct S); va_end(ap); return s.c; }
static int twice(int n, ...) {
    va_list ap, copy; va_start(ap, n); va_copy(copy, ap);
    int total = 0;
    for (int i = 0; i < n; ++i) total += va_arg(ap, int);
    for (int i = 0; i < n; ++i) total += va_arg(copy, int);
    va_end(ap); va_end(copy); return total;
}
static double average(int n, ...) {
    va_list ap; va_start(ap, n); double s = 0;
    for (int i = 0; i < n; ++i) s += va_arg(ap, double);
    va_end(ap); return s / n;
}
int (*volatile through_pointer)(char *, const char *, ...) = format;
int (*volatile sum_pointer)(int, ...) = sum;
int main(void) {
    char buf[128];
    format(buf, "%d|%u|%x|%c|%s|%%", -42, 4000000000u, 0xBEEF, 'Z', "hi");
    if (!same(buf, "-42|4000000000|beef|Z|hi|%")) return 1;
    format(buf, "%d %lld %d %llx", 1, 5000000000LL, 2, 0x123456789ABCull);
    if (!same(buf, "1 5000000000 2 123456789abc")) return 2;
    format(buf, "%d %f %s %f", 7, 3.25, "x", -0.5);
    if (!same(buf, "7 3.250 x -0.500")) return 3;
    if (through_pointer(buf, "%s=%d", "n", 9) != 3 || !same(buf, "n=9")) return 4;
    if (sum(10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10) != 55 || sum(0) != 0) return 5;
    if (sum_pointer(3, 100, 20, 3) != 123) return 6;
    if (second_wide(0, 7, 5000000000LL, 9) != 5000000016LL) return 7;
    struct S s = {1, 2, 3};
    if (third(0, s) != 3) return 8;
    if (twice(3, 10, 20, 30) != 120) return 9;
    if (average(3, 1.0, 2.0, 6.0) != 3.0) return 10;
    return 42;
}
""", name='variadic')

    def test_variadic_diagnostics(self):
        # Extra arguments are positional stack words: a by-value aggregate
        # (byval) cannot be one, and imported (WAL) functions are never variadic.
        source = self.ir('''
%big = type { [9 x i32] }
define i32 @f(i32 %n, ...) {
  ret i32 %n
}
define i32 @main() {
  %v = alloca %big
  %r = call i32 (i32, ...) @f(i32 1, ptr byval(%big) %v)
  ret i32 %r
}
''', 'byval.ll')
        result = self.driver(source, '-o', self.work / 'x.wax', success=False)
        self.assertIn('variadic', result.stderr)
        (self.work / 'lib.exports').write_text('lib_f fn(u32)->u32\n', encoding='utf-8')
        (self.work / 'lib.c').write_text('unsigned lib_f(unsigned a) { return a; }\n', encoding='utf-8')
        self.driver('lib.c', '--wal', '--exports', 'lib.exports', '-o', 'lib.wal')
        (self.work / 'app.c').write_text(
            'unsigned lib_f(unsigned, ...);\n'
            'int main(void) { return (int)lib_f(1, 2); }\n', encoding='utf-8')
        result = self.driver('app.c', '--wax3', '--import-wal', 'lib.wal', '--origin', '0x800000',
                             '--stack-top', '0xC00000', '-o', 'app.wax', success=False)
        self.assertIn('variadic', result.stderr)

    def test_atomic_operations_from_c(self):
        # Extension a: every operation on 8/16/32 bits at every byte offset returns the old
        # value, stores what the plain operator computes and leaves the other bytes of the
        # (big-endian) word alone. `signed char` makes __atomic_fetch_max a signed one.
        source = r"""
#include <stdint.h>
static union { uint32_t word; uint8_t b[4]; } cell;
static volatile uint32_t seeds[] = {0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffffffffu, 0x12345678u};
static int fail;

#define OP(call, expected) do { \
    cell.word = 0xa1b2c3d4u; *p = a; \
    __typeof__(*p) old = *p, r = (call), now = *p; \
    if (r != old || now != (__typeof__(*p))(expected)) fail++; \
    *p = old; uint32_t restored = cell.word; \
    cell.word = 0xa1b2c3d4u; *p = a; if (restored != cell.word) fail++; \
} while (0)

#define DEFINE(NAME, T, U) \
__attribute__((noinline)) static void NAME(T *p, T a, T x) { \
    OP(__atomic_fetch_add(p, x, 5), (U)old + (U)x); \
    OP(__atomic_fetch_sub(p, x, 0), (U)old - (U)x); \
    OP(__atomic_fetch_and(p, x, 2), old & x); \
    OP(__atomic_fetch_or(p, x, 3), old | x); \
    OP(__atomic_fetch_xor(p, x, 4), old ^ x); \
    OP(__atomic_fetch_nand(p, x, 5), ~(old & x)); \
    OP(__atomic_exchange_n(p, x, 5), x); \
    OP(__atomic_fetch_max(p, x, 5), old > x ? old : x); \
    OP(__atomic_fetch_min(p, x, 5), old < x ? old : x); \
    T e; \
    cell.word = 0xa1b2c3d4u; *p = a; e = *p; \
    if (!__atomic_compare_exchange_n(p, &e, x, 0, 5, 5) || *p != x || e != (T)a) fail++; \
    *p = a; e = (T)((U)a ^ 1); \
    if (__atomic_compare_exchange_n(p, &e, x, 0, 4, 2) || *p != (T)a || e != (T)a) fail++; \
    if (__sync_val_compare_and_swap(p, a, x) != (T)a || *p != x) fail++; \
    __atomic_store_n(p, a, 5); if (__atomic_load_n(p, 5) != (T)a) fail++; \
    __atomic_store_n(p, x, 3); if (__atomic_load_n(p, 2) != (T)x) fail++; \
    __atomic_signal_fence(5); __sync_synchronize(); \
}
#define UNSIGNED(NAME, T) \
__attribute__((noinline)) static void NAME(T *p, T a, T x) { \
    OP(__atomic_fetch_max(p, x, 5), old > x ? old : x); \
    OP(__atomic_fetch_min(p, x, 5), old < x ? old : x); \
    OP(__atomic_fetch_uinc(p, x, 5), old >= x ? 0 : (T)(old + 1)); \
    OP(__atomic_fetch_udec(p, x, 5), old == 0 || old > x ? x : (T)(old - 1)); \
}
DEFINE(s8, int8_t, uint8_t) DEFINE(s16, int16_t, uint16_t) DEFINE(s32, int32_t, uint32_t)
UNSIGNED(u8, uint8_t) UNSIGNED(u16, uint16_t) UNSIGNED(u32, uint32_t)

int main(void) {
    for (int i = 0; i < 9; i++)
        for (int j = 0; j < 9; j++) {
            uint32_t a = seeds[i], x = seeds[j];
            for (int n = 0; n < 4; n++) { s8((int8_t *)&cell.b[n], a, x); u8(&cell.b[n], a, x); }
            for (int n = 0; n < 4; n += 2) { s16((int16_t *)&cell.b[n], a, x); u16((uint16_t *)&cell.b[n], a, x); }
            s32((int32_t *)&cell.word, a, x); u32(&cell.word, a, x);
        }
    return fail ? 1 : 42;
}
"""
        self.run_c(source, opts=('-O0', '-O2'), frames=600, name='atomics')

    def test_atomic_float_operations(self):
        source = r"""
static float f = 1.5f;
int main(void) {
    volatile float two = 2.0f, nine = 9.0f;
    int ok = __atomic_fetch_add(&f, two, 5) == 1.5f && f == 3.5f;
    ok += __atomic_fetch_sub(&f, nine, 5) == 3.5f && f == -5.5f;
    ok += __atomic_exchange_n((unsigned *)&f, 0x40000000u, 5) == 0xc0b00000u && f == 2.0f;
#ifdef __SRC32_FPU__
    ok += __atomic_fetch_max(&f, nine, 5) == 2.0f && f == 9.0f;
    ok += __atomic_fetch_min(&f, two, 5) == 9.0f && f == 2.0f;
#else
    ok += 2;
#endif
    return ok == 5 ? 42 : ok;
}
"""
        self.run_c(source, opts=('-O0', '-O2'), name='atomic_float')
        self.run_c(source, opts=('-O0', '-O2'), name='atomic_soft', flags=('--no-fpu',))

    def test_atomic_ir_operations_and_memory_orders(self):
        # The operations C has no builtin for, then the FENCEs of doc/spec_CPU.md §4.9:
        # 1 (acquire load) + 2 (seq_cst load) + 1 (release store) + 2 (seq_cst store) + 1.
        self.ir("""
@v = global i16 5
@w = global i32 7
@p = global ptr null
define i32 @main() {
  %a = atomicrmw usub_cond ptr @v, i16 3 seq_cst
  %b = atomicrmw usub_cond ptr @v, i16 3 seq_cst
  %c = atomicrmw usub_sat ptr @v, i16 3 seq_cst
  %d = atomicrmw usub_sat ptr @w, i32 3 monotonic
  %e = atomicrmw usub_cond ptr @w, i32 9 monotonic
  %f = atomicrmw xchg ptr @p, ptr @w seq_cst
  %g = load atomic ptr, ptr @p monotonic, align 4
  %h = cmpxchg ptr @p, ptr @w, ptr null seq_cst seq_cst
  %old = extractvalue { ptr, i1 } %h, 0
  %won = extractvalue { ptr, i1 } %h, 1
  %k0 = icmp eq i16 %a, 5
  %k1 = icmp eq i16 %b, 2
  %k2 = icmp eq i16 %c, 2
  %v = load i16, ptr @v
  %k3 = icmp eq i16 %v, 0
  %k4 = icmp eq i32 %d, 7
  %k5 = icmp eq i32 %e, 4
  %k6 = icmp eq ptr %f, null
  %k7 = icmp eq ptr %g, @w
  %k8 = icmp eq ptr %old, @w
  %x0 = and i1 %k0, %k1
  %x1 = and i1 %k2, %k3
  %x2 = and i1 %k4, %k5
  %x3 = and i1 %k6, %k7
  %x4 = and i1 %k8, %won
  %y0 = and i1 %x0, %x1
  %y1 = and i1 %x2, %x3
  %y2 = and i1 %y0, %y1
  %all = and i1 %y2, %x4
  %r = select i1 %all, i32 42, i32 1
  ret i32 %r
}
""", 'rmw.ll')
        self.driver('rmw.ll', '-o', 'rmw.wax')
        for cpu in ('scalar', 'pipeline', 'cached'):
            self.execute(self.work / 'rmw.wax', 42, cpu)
        self.ir("""
@w = global i32 7
define i32 @main() {
  %a = load atomic i32, ptr @w monotonic, align 4
  %b = load atomic i32, ptr @w acquire, align 4
  %c = load atomic i32, ptr @w seq_cst, align 4
  store atomic i32 1, ptr @w monotonic, align 4
  store atomic i32 2, ptr @w release, align 4
  store atomic i32 %c, ptr @w seq_cst, align 4
  fence acquire
  fence syncscope("singlethread") seq_cst
  %d = load atomic i32, ptr @w syncscope("singlethread") seq_cst, align 4
  ret i32 %d
}
""", 'order.ll')
        self.driver('order.ll', '-S', '-o', 'order.a')
        text = (self.work / 'order.a').read_text(encoding='utf-8')
        self.assertEqual(len(re.findall(r'(?m)^\s*FENCE\b', text)), 7, text)

    def test_atomic_diagnostics(self):
        for name, body, flags, message in (
                ('wide', '  %a = atomicrmw add ptr @w, i64 1 seq_cst', (), 'wider than 32 bits'),
                ('load', '  %a = load atomic i64, ptr @w seq_cst, align 8', (), 'wider than 32 bits'),
                ('double', '  %a = atomicrmw fadd ptr @w, double 1.0 seq_cst', (), 'wider than 32 bits'),
                ('fmin', '  %a = atomicrmw fmin ptr @w, float 1.0 seq_cst', ('--no-fpu',), 'needs the FPU')):
            self.ir('@w = global i64 0\ndefine i32 @main() {\n' + body + '\n  ret i32 0\n}\n', name + '.ll')
            result = self.driver(name + '.ll', *flags, '-o', name + '.wax', success=False)
            self.assertIn(message, result.stdout + result.stderr)

    def test_float_instructions_against_ieee_vectors(self):
        # float/double are carried as bit patterns and every instruction calls
        # a compiler-rt compatible routine built on Berkeley SoftFloat. The
        # vectors (tools/llvm-src32/fp_vectors.py) come from the host's IEEE
        # arithmetic: + - * / fmod sqrt copysign fabs fneg, all comparison
        # predicates with NaN, and conversions in both directions.
        sys.path.insert(0, str(HERE))
        try:
            import fp_vectors
        finally:
            sys.path.pop(0)
        self.run_c(fp_vectors.program(), opts=('-O0', '-O2'), cpus=('scalar',), frames=400, name='vectors',
                   flags=('--no-fpu',))

    def test_fpu_instructions_against_ieee_vectors(self):
        # The same vectors on the FPU (the default): binary32 runs on Extension F, binary64
        # still in SoftFloat, and both must agree with the host.
        sys.path.insert(0, str(HERE))
        try:
            import fp_vectors
        finally:
            sys.path.pop(0)
        self.run_c(fp_vectors.program(), opts=('-O0', '-O2'), cpus=('scalar', 'pipeline'), frames=400,
                   name='fpu_vectors')

    def test_fpu_replaces_the_runtime_calls(self):
        source = """
#ifndef __SRC32_FPU__
#error __SRC32_FPU__ is not defined
#endif
float sqrtf(float);
volatile float a = 9.0f, b = 0.5f;
int main(void) {
    float x = a, y = b;
    float r = sqrtf(x) + __builtin_sqrtf(x) * y - x / y + __builtin_fmaf(x, y, y);
    int i = (int)r; unsigned u = (unsigned)x; float back = (float)i + (float)u;
    return (r == -8.5f ? 0 : 100) + (x < y) + (x > y) * 2 + (int)back + 39;
}
"""
        self.run_c(source, expected=42, opts=('-O0', '-O2'), name='fpu_ops')
        self.driver('fpu_ops.c', '-O2', '-S', '-o', 'fpu_ops.a')
        text = (self.work / 'fpu_ops.a').read_text(encoding='utf-8')
        for mnemonic in ('FADD', 'FSUB', 'FMUL', 'FDIV', 'FSQRT', 'FMAD', 'FFTS', 'FFTU', 'FSTF', 'FUTF', 'FLT'):
            self.assertRegex(text, rf'(?m)^\s*{mnemonic} ')
        for routine in ('__addsf3', '__divsf3', '__floatsisf'):
            self.assertNotIn('llvm_' + routine.encode().hex() + ':', text)

    def test_fpu_ir_intrinsics_saturate_and_ignore_one_nan(self):
        (self.work / 'sat.ll').write_text("""
target datalayout = "E-m:m-p:32:32-i8:8:32-i16:16:32-i64:64-n32-S64"
target triple = "mips-unknown-none"
declare i32 @llvm.fptosi.sat.i32.f32(float)
declare i32 @llvm.fptoui.sat.i32.f32(float)
declare i8 @llvm.fptosi.sat.i8.f32(float)
declare float @llvm.minnum.f32(float, float)
declare float @llvm.maxnum.f32(float, float)
@nan = global i32 2143289344
@big = global i32 1325400064
@three = global i32 1077936128
define i32 @main() {
  %np = load volatile float, ptr @nan
  %bp = load volatile float, ptr @big
  %tp = load volatile float, ptr @three
  %a = call i32 @llvm.fptosi.sat.i32.f32(float %np)
  %b = call i32 @llvm.fptoui.sat.i32.f32(float %np)
  %c = call i32 @llvm.fptosi.sat.i32.f32(float %bp)
  %d = call i8 @llvm.fptosi.sat.i8.f32(float %bp)
  %lo = call float @llvm.minnum.f32(float %np, float %tp)
  %hi = call float @llvm.maxnum.f32(float %tp, float %np)
  %e = fptosi float %lo to i32
  %f = fptosi float %hi to i32
  %ok0 = icmp eq i32 %a, 0
  %ok1 = icmp eq i32 %b, 0
  %ok2 = icmp eq i32 %c, 2147483647
  %ok3 = icmp eq i8 %d, 127
  %ok4 = icmp eq i32 %e, 3
  %ok5 = icmp eq i32 %f, 3
  %x0 = and i1 %ok0, %ok1
  %x1 = and i1 %ok2, %ok3
  %x2 = and i1 %ok4, %ok5
  %x3 = and i1 %x0, %x1
  %all = and i1 %x3, %x2
  %r = select i1 %all, i32 42, i32 1
  ret i32 %r
}
""", encoding='utf-8')
        self.driver('sat.ll', '-o', 'sat.wax')
        for cpu in ('scalar', 'pipeline'):
            self.execute(self.work / 'sat.wax', 42, cpu)

    def test_float_language_features(self):
        self.run_c(r"""
#include <stdint.h>
struct Vec { float x, y; };
struct Mixed { int tag; double weight; float scale; };
static const struct Mixed table[] = {{1, 0.5, 2.0f}, {2, 1.25, -1.5f}, {3, 1e10, 3.0e-3f}};
static const double constants[] = {0.1, -0.0, 1.0 / 3.0, 3.141592653589793};
static float scale(float v, float k) { return v * k; }
static struct Vec make(float a, float b) { struct Vec v = {a, b}; return v; }
static double mixed(int a, double b, float c, long long d, double e, char f) { return a + b + c + (double)d + e + f; }
static float pick(int sel, float a, float b) { return sel ? a : b; }
static float apply(float (*f)(float, float), float a, float b) { return f(a, b); }
static float add(float a, float b) { return a + b; }
static float fsum(const float *v, int n) { float s = 0; for (int i = 0; i < n; ++i) s += v[i]; return s; }
static double newton_sqrt(double x) { double g = x; for (int i = 0; i < 30; ++i) g = (g + x / g) / 2; return g; }
double sqrt(double);
volatile float vf = 1.5f;
volatile double vd = -2.5;
float global_f = 0.25f;
int main(void) {
    union { float f; uint32_t u; } bits;
    bits.f = 1.0f; if (bits.u != 0x3F800000u) return 1;
    struct Vec v = make(1.5f, 2.5f);
    if (v.x + v.y != 4.0f) return 2;
    if (table[1].weight * table[1].scale != -1.875) return 3;
    if (table[2].weight != 1e10 || table[2].scale != 3.0e-3f) return 4;
    if (constants[0] != 0.1 || constants[2] * 3.0 != 1.0 || constants[3] < 3.14159 || constants[3] > 3.1416) return 5;
    union { double d; uint64_t u; } negzero; negzero.d = constants[1];
    if (negzero.u != 0x8000000000000000ull) return 6;
    if (mixed(1, 2.0, 3.0f, 4, 5.5, 6) != 21.5) return 7;
    if (pick(1, vf, 9.0f) != 1.5f || pick(0, 9.0f, vf) != 1.5f) return 8;
    if (apply(add, 0.5f, 0.25f) != 0.75f || apply(scale, 3.0f, 0.5f) != 1.5f) return 9;
    float vec[4] = {0.5f, 1.5f, 2.0f, 4.0f};
    if (fsum(vec, 4) != 8.0f) return 10;
    if (newton_sqrt(2.0) * newton_sqrt(2.0) < 1.9999999 || sqrt(vd * vd) != 2.5) return 11;
    global_f += vf; if (global_f != 1.75f) return 12;
    int i = 0; float acc = 0;
    while (acc < 10.0f) { acc += 0.75f; ++i; }
    if (i != 14) return 13;
    if ((int)(vd * 3.0) != -7 || (unsigned)(vf * 100.0f) != 150) return 14;
    float nan = vf - vf; nan = nan / nan;
    if (nan == nan || !(nan != nan) || nan < 0.0f || nan >= 0.0f) return 15;
    return 42;
}
""", name='language')

    def test_float_runtime_is_linked_on_demand_and_overridable(self):
        symbol = lambda name: 'llvm_' + name.encode().hex() + ':'
        (self.work / 'plain.c').write_text('int main(void) { return 42; }\n', encoding='utf-8')
        self.driver('plain.c', '-S', '-o', 'plain.a')
        plain = (self.work / 'plain.a').read_text(encoding='utf-8')
        self.assertNotIn(symbol('__addsf3'), plain)
        self.assertNotIn(symbol('softfloat_roundPackToF32'), plain)
        (self.work / 'one.c').write_text(
            'volatile float a = 1.0f, b = 2.0f;\nint main(void) { return a + b == 3.0f ? 42 : 1; }\n',
            encoding='utf-8')
        self.driver('one.c', '--no-fpu', '-S', '-O1', '-o', 'one.a')
        text = (self.work / 'one.a').read_text(encoding='utf-8')
        # Only the routines the program reaches are emitted.
        for name in ('__addsf3', '__eqsf2', 'f32_add'):
            self.assertIn(symbol(name), text)
        for name in ('__mulsf3', '__adddf3', 'f64_add', 'fmodf', 'f32_sqrt'):
            self.assertNotIn(symbol(name), text)
        # A program that defines a routine itself keeps its own.
        (self.work / 'own.c').write_text(
            'unsigned __addsf3(unsigned a, unsigned b) { return 0x40E00000u; }\n'
            'volatile float a = 1.0f, b = 2.0f;\nint main(void) { return a + b == 7.0f ? 42 : 1; }\n',
            encoding='utf-8')
        self.driver('own.c', '--no-fpu', '-O1', '-o', 'own.wax')
        self.execute(self.work / 'own.wax', 42)

    def test_float_ir_intrinsics_and_diagnostics(self):
        source = self.ir('''
declare double @llvm.fmuladd.f64(double, double, double)
declare float @llvm.sqrt.f32(float)
declare float @llvm.fabs.f32(float)
declare float @llvm.copysign.f32(float, float)
define i32 @main() {
  %a = call double @llvm.fmuladd.f64(double 3.0, double 4.0, double 0.5)
  %s = call float @llvm.sqrt.f32(float 16.0)
  %m = call float @llvm.fabs.f32(float -2.5)
  %c = call float @llvm.copysign.f32(float 2.0, float -1.0)
  %n = fneg float %m
  %ai = fptosi double %a to i32
  %si = fptosi float %s to i32
  %ci = fptosi float %c to i32
  %ni = fptoui float %m to i32
  %eq = fcmp ueq float %n, %c
  %ez = zext i1 %eq to i32
  %t0 = add i32 %ai, %si
  %t1 = add i32 %t0, %ci
  %t2 = add i32 %t1, %ni
  %t3 = add i32 %t2, %ez
  %r = add i32 %t3, 26
  ret i32 %r
}
''', 'fp.ll')
        # 12 + 4 - 2 + 2 + (-2.5 ueq -2.0: false = 0) + 26 = 42
        image = self.work / 'fp.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)
        for text, message in (
                ('define i32 @main() {\n  %x = fadd half 1.0, 2.0\n  ret i32 0\n}\n', 'half'),
                ('define i32 @main() {\n  %x = fadd <2 x float> zeroinitializer, zeroinitializer\n  ret i32 0\n}\n', 'vector')):
            bad = self.ir(text, 'bad.ll')
            self.assertIn(message, self.driver(bad, '-o', self.work / 'bad.wax', success=False).stderr)

    def test_cpp_example_with_c_sdk(self):
        example = ROOT / 'examples/hello-cpp'
        # Exercise each C++ extension, constructor/method mangling across TUs,
        # C SDK linkage, constexpr and PCG VRAM checks at every supported -O.
        main = self.work / 'main.cc'
        main.write_text((example / 'main.cpp').read_text(encoding='utf-8'), encoding='utf-8')
        counter = self.work / 'counter.cxx'
        counter.write_text((example / 'counter.cpp').read_text(encoding='utf-8'), encoding='utf-8')
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(main, counter, ROOT / 'sdk/cpt32/src/pcg.c',
                            ROOT / 'sdk/cpt32/src/print.c', '-I', example,
                            '-I', ROOT / 'sdk/cpt32/include', opt, '-o', image)
                for cpu in ('scalar', 'pipeline'):
                    self.execute(image, 42, cpu)
        image = self.work / 'cpp.wax'
        self.driver(example / 'main.cpp', example / 'counter.cpp',
                    ROOT / 'sdk/cpt32/src/pcg.c', ROOT / 'sdk/cpt32/src/print.c',
                    '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        self.execute(image, 42)

    def test_cpp_dynamic_global_initialization_rejected(self):
        source = self.work / 'global.cpp'
        source.write_text('''
extern "C" int read_value();
int value = read_value();
extern "C" int read_value() { return 42; }
extern "C" int main() { return value; }
''', encoding='utf-8')
        result = self.driver(source, '-o', self.work / 'global.wax', success=False)
        self.assertIn('unsupported linkage appending', result.stderr)

    def test_pcg_cursor_attributes_follow_current_colors(self):
        source = self.work / 'pcg-cursor.c'
        source.write_text(r'''
#include <cpt32/pcg.h>
#include <cpt32/mmio.h>
static int attrs(unsigned cell) {
    return CPT32_MMIO8(pcg_vram_base + 0x1000 + cell) == 0x12 &&
           CPT32_MMIO8(pcg_vram_base + 0x2000 + cell) == 0x23;
}
int main(void) {
    pcg_initPCG();
    if (CPT32_MMIO8(pcg_vram_base + 0x1000) != 63 ||
        CPT32_MMIO8(pcg_vram_base + 0x2000) != 0) return 1;
    for (unsigned mode = 0; mode < 3; ++mode) {
        if (mode == 0) pcg_col40();
        if (mode == 1) pcg_col80();
        if (mode == 2) pcg_mode80x16();
        pcg_scroll_y = pcg_cell_height * 29;
        pcg_locate(pcg_width - 1, 29);
        pcg_colorfg(0x12); pcg_colorbg(0x23);
        unsigned previous = 28 * pcg_width + pcg_width - 1;
        if (!attrs(previous)) return 2;
        pcg_cls(0x15);
        if (!attrs(previous)) return 3;
        for (unsigned i = 0; i < 0x1000; ++i) {
            if (CPT32_MMIO8(pcg_vram_base + i) != 0) return 4;
            if (i != previous &&
                (CPT32_MMIO8(pcg_vram_base + 0x1000 + i) != 0x15 ||
                 CPT32_MMIO8(pcg_vram_base + 0x2000 + i) != 0x15)) return 5;
        }
        pcg_putcscr('A');
        if (!attrs(previous) || !attrs(29 * pcg_width)) return 6;
        if (CPT32_MMIO8(pcg_vram_base + previous) != 'A') return 7;
        if (CPT32_MMIO8(0x8000f005) != 0 ||
            CPT32_MMIO8(0x8000f006) != 29) return 8;
    }
    /* Deterministic visible cursor: custom palette, one set glyph pixel. */
    CPT32_MMIO8(0x8000f008) = 0;
    CPT32_MMIO8(0x8000f009) = 0;
    CPT32_MMIO8(pcg_vram_base + 0x21000) = 0x80;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x12 * 3) = 17;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x12 * 3 + 1) = 83;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x12 * 3 + 2) = 149;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x23 * 3) = 29;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x23 * 3 + 1) = 101;
    CPT32_MMIO8(pcg_vram_base + 0x12c00 + 0x23 * 3 + 2) = 211;
    return 42;
}
''', encoding='utf-8')
        for opt in ('-O0', '-O2'):
            image = self.work / ('cursor' + opt[1:] + '.wax')
            self.driver(source, ROOT / 'sdk/cpt32/src/pcg.c',
                        '-I', ROOT / 'sdk/cpt32/include', opt, '-o', image)
            for cpu in ('scalar', 'pipeline'):
                with self.subTest(optimization=opt, cpu=cpu):
                    result = subprocess.run(
                        [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '128',
                         '--expect-pixel', '0:464=0x1d65d3',
                         '--expect-pixel', '1:464=0x115395'],
                        cwd=self.work, capture_output=True, text=True, timeout=120)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn('PASS:', result.stdout)

    def test_cpt32_halt_waits_for_irq_then_resumes(self):
        source = self.work / 'halt.c'
        source.write_text('''
#include <cpt32/cpu.h>
#include <stdint.h>

#define IRQC_PENDING (*(volatile uint16_t *)0xFFFF0040u)
#define IRQC_ENABLE (*(volatile uint16_t *)0xFFFF0044u)
static volatile uint32_t wake_count;

void irqc_dispatch(void) {
    if ((IRQC_PENDING & IRQC_ENABLE & 1u) != 0u) {
        IRQC_PENDING = 1u;
        ++wake_count;
    }
}

int main(void) {
    IRQC_PENDING = 0xFFFFu;
    IRQC_ENABLE = 1u;
    cpt32_halt();
    IRQC_ENABLE = 0u;
    return wake_count != 0u ? 42 : 101;
}
''', encoding='utf-8')
        image = self.work / 'halt.wax'
        self.driver(source, '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')

    def test_cpt32_dmac_blit_helpers(self):
        # sdk/cpt32 dmac.h: keyed 2D copy, XOR ROP, VRAM fill, and the
        # config-error / unavailable results (doc/spec_BMC_DMAC.md §2.4).
        source = self.work / 'blit.c'
        source.write_text('''
#include <cpt32/dmac.h>
#include <stdint.h>

static uint8_t src[2][4] = {{0, 5, 0, 6}, {7, 0, 8, 9}};
static uint8_t dst[3][8];
static uint32_t xor_src = 0x0F0F0F0Fu, xor_dst = 0xFF00FF00u;

int main(void) {
    uint32_t r, c;
    dmac_blit_t b;
    if (!dmac_has_blit()) return 1;
    for (r = 0; r < 3; ++r)
        for (c = 0; c < 8; ++c) dst[r][c] = 0xAA;
    b.src = (uint32_t)(uintptr_t)&src[0][0];
    b.dst = (uint32_t)(uintptr_t)&dst[1][2];
    b.row_bytes = 4; b.rows = 2; b.src_stride = 4; b.dst_stride = -8;
    b.flags = DMAC_WIDTH_8 | DMAC_KEY_EN; b.key = 0;
    if (dmac_blit(2, &b) != DMAC_OK) return 2;
    /* Row 0 lands on dst[1], row 1 on dst[0] (negative stride); 0 is clear. */
    if (dst[1][2] != 0xAA || dst[1][3] != 5 || dst[1][4] != 0xAA || dst[1][5] != 6)
        return 3;
    if (dst[0][2] != 7 || dst[0][3] != 0xAA || dst[0][4] != 8 || dst[0][5] != 9)
        return 4;
    if (dst[0][1] != 0xAA || dst[0][6] != 0xAA || dst[2][2] != 0xAA) return 5;

    b.src = (uint32_t)(uintptr_t)&xor_src;
    b.dst = (uint32_t)(uintptr_t)&xor_dst;
    b.row_bytes = 4; b.rows = 1; b.src_stride = 0; b.dst_stride = 0;
    b.flags = DMAC_WIDTH_32 | DMAC_ROP_XOR; b.key = 0;
    if (dmac_blit(3, &b) != DMAC_OK || xor_dst != 0xF00FF00Fu) return 6;

    if (dmac_fill(4, 0x10000100u, 64, 8, 3, DMAC_WIDTH_16, 0x7C00u) != DMAC_OK)
        return 7;
    for (r = 0; r < 3; ++r) {
        volatile uint16_t *row = (volatile uint16_t *)(uintptr_t)(0x10000100u + r * 64u);
        if (row[0] != 0x7C00u || row[3] != 0x7C00u || row[4] != 0u) return 8;
    }

    b.rows = 0;
    if (dmac_blit(5, &b) != DMAC_E_CONFIG) return 9;
    if (dmac_blit(6, &b) != DMAC_E_UNAVAILABLE) return 10;
    return 42;
}
''', encoding='utf-8')
        for opt in ('-O0', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(source, ROOT / 'sdk/cpt32/src/dmac.c',
                            '-I', ROOT / 'sdk/cpt32/include', opt, '-o', image)
                self.execute(image, 42)
                self.execute(image, 42, 'pipeline')

    def test_user_mode_syscall_example(self):
        # Extension P: kernel.c runs user.c in user mode; user.c checks the
        # caller mode, a SYSCALL result, the context byte path and a refused
        # kernel-memory poke, then exits with 42 through SYSCALL 0.
        example = ROOT / 'examples/syscall-user-c'
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(example / 'user.c', example / 'kernel.c',
                            ROOT / 'sdk/cpt32/src/pcg.c', '-I', ROOT / 'sdk/cpt32/include',
                            opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        self.execute(image, 42, cpu)

    def test_irq_and_syscall_handlers_share_the_vector_register(self):
        # Every vector slot is JR R30, so with both handlers R30 names an entry
        # that tells them apart by CAUSE and leaves the registers untouched.
        source = self.work / 'both.c'
        source.write_text('''#include <cpt32/cpu.h>
#define IRQC_PENDING (*(volatile uint16_t *)0xFFFF0040u)
#define IRQC_ENABLE (*(volatile uint16_t *)0xFFFF0044u)
static volatile uint32_t irqs, calls;
void irqc_dispatch(void) {
    if (IRQC_PENDING & IRQC_ENABLE & 1u) { IRQC_PENDING = 1u; ++irqs; }
}
void syscall_dispatch(cpt32_trap_frame *frame) {
    ++calls;
    frame->r[1] = frame->r[1] * 10u + frame->r[2];
}
int main(void) {
    if (cpt32_syscall(1, 0, 3, 4, 0, 0) != 34u) return 1;
    IRQC_PENDING = 0xFFFFu;
    IRQC_ENABLE = 1u;
    cpt32_halt();
    IRQC_ENABLE = 0u;
    if (irqs == 0u) return 2;
    if (cpt32_syscall(1, 0, 5, 6, 0, 0) != 56u) return 3;
    return calls == 2u ? 42 : 4;
}
''', encoding='utf-8')
        image = self.work / 'both.wax'
        self.driver(source, '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
            with self.subTest(cpu=cpu):
                self.execute(image, 42, cpu)

    def test_user_mode_store_to_kernel_memory_faults(self):
        # The control program exits with 42. With -DTOUCH the user code first
        # stores to kernel data; the protection fault reaches the default
        # bus-error slot (HALT), which stops before the exit.
        source = self.work / 'touch.c'
        source.write_text('''#include <cpt32/cpu.h>
volatile uint32_t kernel_word;
void user_entry(void) {
#ifdef TOUCH
    kernel_word = 1;
#endif
    CPT32_SYSCALL1(0, 42);
    for (;;) {}
}
void user_end(void) {}
void syscall_dispatch(cpt32_trap_frame *frame) { cpt32_return_to_kernel(frame->r[1]); }
int main(void) {
    cpt32_mtsr(CPT32_SR_RGN_START(0), (uint32_t)(uintptr_t)user_entry);
    cpt32_mtsr(CPT32_SR_RGN_END(0), (uint32_t)(uintptr_t)user_end);
    cpt32_mtsr(CPT32_SR_RGN_FLAGS(0), CPT32_PERM_R | CPT32_PERM_X);
    cpt32_mtsr(CPT32_SR_RGN_START(1), 0x80000u);
    cpt32_mtsr(CPT32_SR_RGN_END(1), 0x90000u);
    cpt32_mtsr(CPT32_SR_RGN_FLAGS(1), CPT32_PERM_R | CPT32_PERM_W);
    if (kernel_word != 0) return 1;
    return (int)cpt32_run_user(user_entry, 0x90000u);
}
''', encoding='utf-8')
        include = ROOT / 'sdk/cpt32/include'
        control = self.work / 'control.wax'
        self.driver(source, '-I', include, '-o', control)
        touch = self.work / 'touch.wax'
        self.driver(source, '-I', include, '-DTOUCH', '-o', touch)
        for cpu in ('scalar', 'pipeline'):
            with self.subTest(cpu=cpu):
                self.execute(control, 42, cpu)
                result = subprocess.run(
                    [str(self.harness), str(touch), '42', '--cpu', cpu],
                    cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                    errors='replace', timeout=120)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_protected_wax_output(self):
        sys.path.insert(0, str(ROOT / 'tools/wax'))
        from wax import parse as parse_wax, user_regions
        source = self.work / 'app.c'
        source.write_text('int counter = 5;\nint main(void) { return counter + 37; }\n',
                          encoding='utf-8')
        image = self.work / 'app.wax'
        self.driver(source, '--protected', '--origin', '0x10000', '--stack-top', '0x40000',
                    '--user-stack-size', '0x2000', '-o', image)
        parsed = parse_wax(image.read_bytes())
        self.assertEqual(parsed['protection'], (0x40000, 0x2000))
        self.assertEqual([block['perm'] for block in parsed['blocks']], [5, 3])
        self.assertEqual(user_regions(parsed)[0], (0x3E000, 0x40000, 3))
        self.assertEqual(parsed['entry'], 0x10000)
        assembly = self.work / 'app.a'
        self.driver(source, '--protected', '--origin', '0x10000', '--stack-top', '0x40000',
                    '-S', '-o', assembly)
        text = assembly.read_text(encoding='utf-8')
        self.assertIn('SYSCALL 0', text)
        self.assertNotIn('HALT', text)
        # Alignment padding between globals splits the sparse assembler's
        # blocks; --protected fills it so data stays one RW block.
        many = self.work / 'many.c'
        many.write_text('char a = 1;\nint b = 2;\nchar c[3] = {3};\nlong long d = 4;\nshort e;\n'
                        'static int big[300];\nchar f = 5;\n'
                        'int main(void) { big[a] = b; return a + b + c[0] + (int)d + e + f + big[1]; }\n',
                        encoding='utf-8')
        image = self.work / 'many.wax'
        self.driver(many, '--protected', '--origin', '0x10000', '--stack-top', '0x40000', '-o', image)
        self.assertEqual([block['perm'] for block in parse_wax(image.read_bytes())['blocks']], [5, 3])

    def test_data_origin_rom_layout(self):
        sys.path.insert(0, str(ROOT / 'tools/wax'))
        from wax import parse as parse_wax
        source = self.work / 'rom.c'
        source.write_text('''int counter = 5;
int zeroed;
int table[3] = {1, 2, 3};
static const char message[] = "ok";
int main(void) {
  counter += 29; zeroed += 2; table[2] += 2;
  return counter + zeroed + table[2] + (message[0] == 'o');
}
''', encoding='utf-8')
        for opt in ('-O0', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(source, opt, '--origin', '0x20000', '--data-origin', '0x80000',
                            '--stack-top', '0x100000', '-o', image)
                blocks = parse_wax(image.read_bytes())['blocks']
                # Writable data is not part of the image; only its load copy is.
                self.assertTrue(all(block['load_address'] + len(block['data']) <= 0x80000
                                    for block in blocks), blocks)
                self.execute(image, 42)
                self.execute(image, 42, 'pipeline')
        self.driver(source, '--data-origin', '0x80004', '-o', self.work / 'odd.wax', success=False)
        self.driver(source, '--data-origin', '0x80000', '--protected', '-o', self.work / 'p.wax',
                    success=False)
        overlap = self.driver(source, '--origin', '0x20000', '--data-origin', '0xFFFF8',
                              '--stack-top', '0x100000', '-o', self.work / 'overlap.wax', success=False)
        self.assertIn('writable data area', overlap.stdout + overlap.stderr)

    def test_jump_intrinsic_sets_r1_and_stack(self):
        source = self.work / 'jump.c'
        source.write_text('''#include <cpt32/cpu.h>
void landing(void) { cpt32_halt(); }
int main(void) {
  cpt32_jump((uint32_t)(uintptr_t)landing, 42u, 0x90000u);
}
''', encoding='utf-8')
        image = self.work / 'jump.wax'
        self.driver(source, '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')

    def test_kernel_trap_context_switch_example(self):
        # kernel_trap stub (doc/spec_Foundation.md §3): cooperative switches
        # that check live values across SYSCALLs, an S-mode idle context left
        # by the timer IRQ, and timer preemption of tasks that never yield.
        example = ROOT / 'examples/kernel-trap-c'
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / ('trap' + opt[1:] + '.wax')
                self.driver(example / 'user.c', example / 'kernel.c',
                            '-I', ROOT / 'sdk/cpt32/include', opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        self.execute(image, 42, cpu)

    def test_foundation_phase1_kernel(self):
        # Foundation phase 1 (doc/foundation_os_plan.md §8): U-mode counters
        # that never yield advance on the 1-tick (10 ms) slice, one process dies on a
        # protection fault while the others keep running, and a SERVICE
        # process checks sleep, priority preemption and syscall errors.
        foundation = ROOT / 'foundation'
        sources = [foundation / 'tests/phase1/user.c', foundation / 'tests/phase1/main.c',
                   *(foundation / 'kernel' / name for name in ('sched.c', 'proc.c', 'mm.c', 'trap.c', 'ipc.c', 'fb.c', 'sgu.c', 'sgc.c', 'vpu.c', 'pec.c', 'input.c', 'slink.c', 'cnet.c', 'cnet_soft.c', 'blk.c', 'wax.c'))]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / ('foundation' + opt[1:] + '.wax')
                self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include',
                            '-I', foundation / 'include', '--origin', '0x10000',
                            '--stack-top', '0x100000', '-D', 'FND_MM_NOMMU_ONLY', opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        result = subprocess.run(
                            [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '90'],
                            cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                            errors='replace', timeout=120)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn('PASS:', result.stdout)
        # At another system clock the kernel reports it and keeps 100 Hz.
        fast = self.work / 'clock100'
        fast.mkdir(exist_ok=True)
        (fast / 'config.yaml').write_text('cpu:\n  clock_mhz: 100\n', encoding='utf-8')
        for cpu in ('cached', 'pipeline'):
            with self.subTest(clock_mhz=100, cpu=cpu):
                result = subprocess.run(
                    [str(self.harness), str(self.work / 'foundationO1.wax'), '42', '--cpu', cpu,
                     '--frames', '90', '--expect-mem-u8', '0x80060090=5'],
                    cwd=fast, capture_output=True, text=True, encoding='utf-8',
                    errors='replace', timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('PASS:', result.stdout)

    def test_foundation_wax_loader(self):
        # Foundation WAX loader (doc/spec_WAX_v3.md §8, spec_Foundation.md
        # §9.2): v3 executables call their WAL graph through descriptors in
        # two slots, RX writes and RW execution fault, a PROTECTED v2 C
        # program runs, rejected spawns change nothing and a freed slot is
        # reused. Host-side format cases: foundation/tests/wax. Spawning
        # takes about 20 frames at -O0 on Scalar, hence 90 frames.
        foundation = ROOT / 'foundation'
        images = self.work / 'images'
        result = subprocess.run(
            [sys.executable, str(foundation / 'tests/wax/build.py'), str(images), '--clang', self.clang],
            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=300)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        sources = [foundation / 'tests/wax/main.c',
                   *(foundation / 'kernel' / name for name in ('sched.c', 'proc.c', 'mm.c', 'trap.c', 'ipc.c', 'fb.c', 'sgu.c', 'sgc.c', 'vpu.c', 'pec.c', 'input.c', 'slink.c', 'cnet.c', 'cnet_soft.c', 'blk.c', 'wax.c'))]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / ('wax' + opt[1:] + '.wax')
                self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include', '-I', foundation / 'include',
                            '-I', images, '--origin', '0x10000', '--stack-top', '0x100000',
                            '-D', 'FND_MM_NOMMU_ONLY', opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        result = subprocess.run(
                            [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '180'],
                            cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                            errors='replace', timeout=120)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn('PASS:', result.stdout)

    def test_foundation_fork(self):
        foundation = ROOT / 'foundation'
        sources = [foundation / 'tests/fork/main.c',
                   *(foundation / 'kernel' / name for name in
                     ('sched.c', 'proc.c', 'mm.c', 'trap.c', 'ipc.c', 'fb.c',
                      'sgu.c', 'sgc.c', 'vpu.c', 'pec.c', 'input.c', 'slink.c', 'cnet.c', 'cnet_soft.c', 'blk.c', 'wax.c'))]
        for slot in (False, True):
            (self.work / 'config.yaml').write_text(
                'memory:\n  ram_mib: 16\n', encoding='utf-8')
            for opt in ('-O0', '-O1', '-O2'):
                with self.subTest(slot=slot, optimization=opt):
                    guest = self.work / 'guest.wax'
                    self.driver(foundation / 'tests/fork/guest.c',
                                '-I', ROOT / 'sdk/cpt32/include', '-I', foundation / 'include',
                                '--protected', '--page-align', '--origin', '0x800000',
                                '--stack-top', '0xC00000', '--user-stack-size', '0x4000',
                                opt, *(['-D', 'SLOT_TEST'] if slot else []), '-o', guest)
                    data = guest.read_bytes()
                    padded = data + bytes(-len(data) % 4)
                    words = ','.join(hex(int.from_bytes(padded[i:i + 4], 'big')) + 'u'
                                     for i in range(0, len(padded), 4))
                    (self.work / 'images.h').write_text(
                        f'static const uint32_t img_guest[] = {{{words}}};\n'
                        f'#define img_guest_size {len(data)}u\n', encoding='utf-8')
                    image = self.work / 'fork.wax'
                    self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include',
                                '-I', foundation / 'include', '-I', foundation / 'kernel',
                                '-I', self.work, '--origin', '0x10000', '--stack-top', '0x100000',
                                opt, *(['-D', 'FND_MM_NOMMU_ONLY'] if slot else []), '-o', image)
                    for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                        with self.subTest(cpu=cpu):
                            result = subprocess.run(
                                [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '600'],
                                cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=300)
                            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                            self.assertIn('PASS:', result.stdout)

    def test_foundation_vm_kernel(self):
        # Foundation on Extension V (doc/foundation_vm_plan.md): the images of
        # the WAX loader test, but two copies of one executable run at once
        # at the same address, protection faults are page faults, and every
        # frame comes back when a process ends. Needs a CPU with V.
        foundation = ROOT / 'foundation'
        images = self.work / 'vm-images'
        result = subprocess.run(
            [sys.executable, str(foundation / 'tests/wax/build.py'), str(images), '--clang', self.clang],
            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=300)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        sources = [foundation / 'tests/vm/main.c',
                   *(foundation / 'kernel' / name for name in ('sched.c', 'proc.c', 'mm.c', 'trap.c', 'ipc.c', 'fb.c', 'sgu.c', 'sgc.c', 'vpu.c', 'pec.c', 'input.c', 'slink.c', 'cnet.c', 'cnet_soft.c', 'blk.c', 'wax.c'))]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / ('vm' + opt[1:] + '.wax')
                self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include', '-I', foundation / 'include',
                            '-I', foundation / 'kernel', '-I', images, '--origin', '0x10000',
                            '--stack-top', '0x100000', opt, '-o', image)
                for cpu in ('scalar', 'cached', 'cached-relaxed', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        result = subprocess.run(
                            [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '180'],
                            cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                            errors='replace', timeout=300)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn('PASS:', result.stdout)

    def test_foundation_wal_from_c(self):
        # WAX v3 from C (--wal, --wax3, --import-wal; doc/spec_WAX_v3.md
        # §6): test.app in slots 5 and 6 calls test.math, which calls
        # test.base, each process with private instances at other bases. The
        # checks are in foundation/tests/wal/app.c; the kernel stops with 42.
        foundation = ROOT / 'foundation'
        kernel = [foundation / 'tests/wal/main.c',
                  *(foundation / 'kernel' / name for name in ('sched.c', 'proc.c', 'mm.c', 'trap.c', 'ipc.c', 'fb.c', 'sgu.c', 'sgc.c', 'vpu.c', 'pec.c', 'input.c', 'slink.c', 'cnet.c', 'cnet_soft.c', 'blk.c', 'wax.c'))]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                images = self.work / ('wal' + opt[1:])
                result = subprocess.run(
                    [sys.executable, str(foundation / 'tests/wal/build.py'), str(images), '--clang', self.clang,
                     opt], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=300)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                image = images / 'kernel.wax'
                self.driver(*kernel, '-I', ROOT / 'sdk/cpt32/include', '-I', foundation / 'include',
                            '-I', images, '--origin', '0x10000', '--stack-top', '0x100000', '-O1',
                            '-D', 'FND_MM_NOMMU_ONLY', '-o', image)
                for cpu in ('scalar', 'pipeline'):
                    with self.subTest(cpu=cpu):
                        result = subprocess.run(
                            [str(self.harness), str(image), '42', '--cpu', cpu, '--frames', '120'],
                            cwd=self.work, capture_output=True, text=True, encoding='utf-8',
                            errors='replace', timeout=120)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn('PASS:', result.stdout)

    def test_wal_layout_and_tables(self):
        sys.path.insert(0, str(ROOT / 'tools/wax'))
        try:
            import wax3
        finally:
            sys.path.pop(0)
        (self.work / 'lib.c').write_text(
            'unsigned lib_value = 7;\n'
            'unsigned lib_get(void) { return lib_value; }\n'
            'long long lib_neg(long long x) { return -x; }\n'
            'static unsigned hidden(void) { return 1; }\n'
            'unsigned lib_one(void) { return hidden(); }\n', encoding='utf-8')
        (self.work / 'lib.exports').write_text(
            '# comment\nlib_one fn()->u32\nlib_get fn()->u32  # trailing\n\n'
            'lib_neg fn(i64)->i64\nlib_value object\n', encoding='utf-8')
        self.driver('lib.c', '--wal', '--image-id', 'test.lib', '--abi-version', '2.3',
                    '--exports', 'lib.exports', '-o', 'lib.wal')
        library = wax3.read_library((self.work / 'lib.wal').read_bytes())
        self.assertEqual((library.image_id, library.abi_major, library.abi_minor, library.call_abi,
                          library.os_id, library.os_major), ('test.lib', 2, 3, 1, 'foundation', 1))
        # Sorted by name; functions have a nonzero extent, the object its size.
        self.assertEqual([(e.name, e.kind, e.signature) for e in library.exports], [
            ('lib_get', wax3.FUNCTION, 'fn()->u32'), ('lib_neg', wax3.FUNCTION, 'fn(i64)->i64'),
            ('lib_one', wax3.FUNCTION, 'fn()->u32'), ('lib_value', wax3.OBJECT, None)])
        self.assertTrue(all(e.size > 0 and e.size % 4 == 0 for e in library.exports[:3]))
        self.assertEqual(library.exports[3].size, 4)
        data = (self.work / 'lib.wal').read_bytes()
        words = [int.from_bytes(data[i:i + 4], 'big') for i in range(0, 160, 4)]
        self.assertEqual(data[4:8], b'\x00\x03\x00\x02')
        self.assertEqual(words[6:10], [0, 0, 0, 0])  # WAL: no base, entry or stack
        self.assertEqual(words[11], 2)  # code RX, data RW
        blocks = [[int.from_bytes(data[words[10] + 24 * b + 4 * i:][:4], 'big') for i in range(6)]
                  for b in range(2)]
        self.assertEqual((blocks[0][0], blocks[0][4], blocks[1][4]), (0, 5, 3))
        (self.work / 'app.c').write_text(
            'unsigned lib_get(void); extern unsigned lib_value;\n'
            'int main(void) { return (int)(lib_get() + lib_value); }\n', encoding='utf-8')
        self.driver('app.c', '--wax3', '--import-wal', 'lib.wal', '--origin', '0x800000',
                    '--stack-top', '0xC00000', '-o', 'app.wax')
        data = (self.work / 'app.wax').read_bytes()
        words = [int.from_bytes(data[i:i + 4], 'big') for i in range(0, 160, 4)]
        self.assertEqual(data[4:8], b'\x00\x03\x00\x01')
        self.assertEqual((words[6], words[7], words[8], words[9]), (0x800000, 0, 0xC00000, 0x4000))
        dependency = [int.from_bytes(data[words[13] + 4 * i:][:4], 'big') for i in range(4)]
        self.assertEqual((words[14], dependency[1], dependency[2]), (1, 2, 3))  # test.lib 2, min 3
        imports = [[int.from_bytes(data[words[19] + 24 * n + 4 * i:][:4], 'big') for i in range(6)]
                   for n in range(words[20])]
        self.assertEqual([(i[2], i[4]) for i in imports], [(wax3.FUNCTION, 0), (wax3.OBJECT, 4)])
        self.assertEqual(imports[1][3] - imports[0][3], 8)  # slots in address order
        # Startup exits with Foundation's proc_exit (spec_Foundation.md §12).
        self.driver('app.c', '--wax3', '--import-wal', 'lib.wal', '--origin', '0x800000',
                    '--stack-top', '0xC00000', '-S', '-o', 'app.a')
        self.assertIn('SYSCALL 17', (self.work / 'app.a').read_text(encoding='utf-8'))

    def test_wal_diagnostics(self):
        (self.work / 'ok.exports').write_text('lib_f fn(u32)->u32\n', encoding='utf-8')

        def wal(source, exports='ok.exports', *extra):
            (self.work / 'lib.c').write_text(source, encoding='utf-8')
            return self.driver('lib.c', '--wal', '--exports', exports, '-o', 'lib.wal', *extra,
                               success=False).stderr
        # No load-time relocation: a pointer in static data cannot work.
        self.assertIn('cannot hold addresses',
                      wal('static int x; int *p = &x;\nunsigned lib_f(unsigned a) { return a + (unsigned)*p; }\n'))
        self.assertIn('does not match fn(u32)->u32', wal('unsigned lib_f(unsigned *a) { return *a; }\n'))
        self.assertIn('does not match', wal('unsigned lib_f(unsigned char a) { return a; }\n'))
        self.assertIn('is not defined', wal('unsigned lib_g(unsigned a) { return a; }\n'))
        (self.work / 'bad.exports').write_text('lib_f fn(u32)->u33\n', encoding='utf-8')
        self.assertIn('invalid signature', wal('unsigned lib_f(unsigned a) { return a; }\n', 'bad.exports'))
        self.assertIn('image ID', wal('unsigned lib_f(unsigned a) { return a; }\n', 'ok.exports',
                                      '--image-id', 'Bad-Name'))
        (self.work / 'lib.c').write_text('unsigned lib_f(unsigned a) { return a + 1; }\n', encoding='utf-8')
        self.driver('lib.c', '--wal', '--exports', 'ok.exports', '-o', 'lib.wal')

        def app(source):
            (self.work / 'app.c').write_text(source, encoding='utf-8')
            return self.driver('app.c', '--wax3', '--import-wal', 'lib.wal', '--origin', '0x800000',
                               '--stack-top', '0xC00000', '-o', 'app.wax', success=False).stderr
        self.assertIn('module descriptor', app(
            'unsigned lib_f(unsigned);\nunsigned (*volatile f)(unsigned);\n'
            'int main(void) { f = lib_f; return (int)f(1); }\n'))
        self.assertIn('does not match', app('int lib_f(int *);\nint main(void) { return lib_f(0); }\n'))
        self.assertIn('need --wax3, --wal', self.driver('app.c', '--import-wal', 'lib.wal', '-o', 'x.wax',
                                                         success=False).stderr)

    def test_kernel_trap_panics_before_first_resume(self):
        # The trap depth starts at 1, so a SYSCALL before cpt32_ctx_resume
        # reaches kernel_panic with its CAUSE and EPC instead of kernel_trap.
        source = self.work / 'panic.c'
        source.write_text('''#include <cpt32/cpu.h>
static const uint32_t halt_code[2] = {0xFC000000u, 0xFC000000u};
static volatile uint32_t trapped;
cpt32_ctx_frame *kernel_trap(cpt32_ctx_frame *f) { trapped = 1; return f; }
void kernel_panic(uint32_t cause, uint32_t epc) {
  uint32_t ok = cause == 0x80030507u && epc != 0u && !trapped && cpt32_trap_depth == 1u
                && cpt32_ctx_current == 0;
  cpt32_jump((uint32_t)(uintptr_t)halt_code, ok ? 42u : 1u, 0x90000u);
}
int main(void) { cpt32_syscall(7, 5, 0, 0, 0, 0); return 2; }
''', encoding='utf-8')
        image = self.work / 'panic.wax'
        self.driver(source, '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')

    def test_kernel_trap_diagnostics(self):
        header = '#include <cpt32/cpu.h>\n'
        trap = 'cpt32_ctx_frame *kernel_trap(cpt32_ctx_frame *f) { return f; }\n'
        panic = 'void kernel_panic(uint32_t c, uint32_t e) { (void)c; (void)e; for (;;) {} }\n'
        main = 'int main(void) { return 0; }\n'
        cases = {
            'nopanic.c': (header + trap + main, [], 'requires void kernel_panic'),
            # Without <cpt32/cpu.h>, whose prototype Clang would check first.
            'signature.c': ('#include <stdint.h>\nvoid kernel_trap(uint32_t *f) { (void)f; }\n'
                            + panic + main, [], 'cpt32_ctx_frame *kernel_trap(cpt32_ctx_frame *)'),
            'combined.c': (header + trap + panic + 'void syscall_dispatch(cpt32_trap_frame *f) { (void)f; }\n'
                           + main, [], 'cannot be combined with syscall_dispatch'),
            'global.c': (header + trap + panic + 'cpt32_ctx_frame *cpt32_ctx_current;\n' + main,
                         [], 'declare it extern'),
            'resume.c': (header + 'static cpt32_ctx_frame f;\n'
                         'int main(void) { cpt32_ctx_resume(&f); }\n', [], 'requires a kernel_trap'),
            'protected.c': (header + trap + panic + main, ['--protected'], 'needs supervisor mode'),
        }
        for name, (text, extra, message) in cases.items():
            with self.subTest(case=name):
                source = self.work / name
                source.write_text(text, encoding='utf-8')
                result = self.driver(source, '-I', ROOT / 'sdk/cpt32/include', *extra,
                                     '-o', self.work / (name + '.wax'), success=False)
                self.assertIn(message, result.stderr)

    def test_extension_p_intrinsic_diagnostics(self):
        header = '#include <cpt32/cpu.h>\n'
        cases = {
            'halt.c': (header + 'int main(void) { cpt32_halt(); return 0; }\n',
                       ['--protected'], 'unavailable with --protected'),
            'handler.c': (header + 'void syscall_dispatch(cpt32_trap_frame *f) { (void)f; }\n'
                          'int main(void) { return 0; }\n', ['--protected'], 'needs supervisor mode'),
            'number.c': (header + 'int main(void) { volatile uint32_t n = 1;\n'
                         'return (int)cpt32_syscall(n, 0, 0, 0, 0, 0); }\n', [],
                         'syscall number must be an integer constant'),
            'range.c': (header + 'int main(void) { return (int)CPT32_SYSCALL0(256); }\n',
                        [], 'out of range'),
            'sr.c': (header + 'int main(void) { return (int)cpt32_mfsr(3); }\n',
                     [], 'system register 0x3 is out of range'),
        }
        for name, (text, extra, message) in cases.items():
            with self.subTest(case=name):
                source = self.work / name
                source.write_text(text, encoding='utf-8')
                result = self.driver(source, '-I', ROOT / 'sdk/cpt32/include', *extra,
                                     '-o', self.work / (name + '.wax'), success=False)
                self.assertIn(message, result.stderr)

    def test_optimized_static_helper_calls(self):
        source = self.work / 'static.c'
        source.write_text('''
#include <stdint.h>
static volatile uint32_t input = 3;
static __attribute__((noinline)) uint64_t helper(uint32_t n, uint64_t x) {
    if (n == 0) return x;
    return helper(n - 1, x + n);
}
int main(void) {
    return helper(input, UINT64_C(0x1234567800000024)) ==
           UINT64_C(0x123456780000002a) ? 42 : 1;
}
''', encoding='utf-8')
        for opt in ('-O1', '-O2'):
            with self.subTest(optimization=opt):
                temps = self.work / opt[1:]
                image = self.work / (opt[1:] + '.wax')
                self.driver(source, opt, '--save-temps', temps, '-o', image)
                # The old conformance project can inline all static helpers;
                # require an actual optimized calling convention regression.
                self.assertIn('fastcc', (temps / 'linked.ll').read_text())
                self.execute(image, 42)
                self.execute(image, 42, 'pipeline')

    def test_optimized_sgub_driver_furnace_stream(self):
        sources = [ROOT / 'sol/cpt32/sgu_music_driver.c'] + [
            ROOT / 'sdk/cpt32/src' / name
            for name in ('sgub.c', 'irqc.c', 'pcg.c')]
        for opt in ('-O0', '-O1', '-O2'):
            with self.subTest(optimization=opt):
                image = self.work / (opt[1:] + '.wax')
                self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include', opt, '-o', image)
                # Validate completed guest IRQs, rather than claiming that the
                # unoptimized dense reset frame fits a real-time frame budget.
                # The bounded drain sends no additional host VSYNCs.
                # Keep Pipeline: the harness's fixed 50M startup budget is
                # insufficient for Scalar's full PCM initialization at -O0.
                result = subprocess.run(
                    [str(self.harness), str(image), '--cpu', 'pipeline',
                     '--music-stream', str(ROOT / 'tests/fixtures/furnace_minimal_v2.sgub'),
                     '--frames', '4', '--allow-running',
                     '--irq-drain-cycles', '40000000',
                     '--expect-mem-u8', '0xFFFF0045=1',
                     '--expect-mem-u8', '0x180FFFFF=128',
                     '--expect-mem-u8', '0x80020801=131',
                     '--expect-mem-u8', '0x80020803=255'],
                    cwd=self.work, capture_output=True, text=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('PASS:', result.stdout)

    def build_3hs816_card(self):
        """Package examples/wasm-3hs816, or skip without the wasm32 target."""
        installed = subprocess.run(['rustup', 'target', 'list', '--installed'],
                                   capture_output=True, text=True)
        if 'wasm32-unknown-unknown' not in installed.stdout:
            self.skipTest('rustup target wasm32-unknown-unknown is not installed')
        manifest = ROOT / 'examples/wasm-3hs816/Cargo.toml'
        result = subprocess.run(
            ['cargo', 'build', '--manifest-path', str(manifest), '--release',
             '--target', 'wasm32-unknown-unknown'],
            capture_output=True, text=True, timeout=600)
        self.assertEqual(result.returncode, 0, result.stderr)
        card = self.work / '3hs816.cpt32card'
        result = subprocess.run(
            [sys.executable, str(ROOT / 'sdk/wasm-expansion-card/package.py'),
             str(ROOT / 'examples/wasm-3hs816/target/wasm32-unknown-unknown/release/cpt32_3hs816.wasm'),
             str(card)], capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        return card

    @staticmethod
    def sgub_v4(period, cards, pools, initial, frames, flags=0):
        """Canonical SGUB v4 bytes (doc/spec_SGUB_v4.md)."""
        def u32(value):
            return value.to_bytes(4, 'big')
        body = bytearray()
        for slot, id_offset, ident, bulk_start, bulk_length in cards:
            entry = bytes([slot, len(ident), 0, 0]) + u32(id_offset) + u32(bulk_start) + u32(bulk_length)
            body += entry + ident.ljust(16, b'\0')
        directory = 48 + len(body)
        offset = directory + 16 * len(pools)
        for index, (kind, data) in enumerate(pools):
            body += index.to_bytes(2, 'big') + bytes([kind, 0]) + u32(len(data)) * 2 + u32(offset)
            offset += len(data)
        for _, data in pools:
            body += data
        initial_offset = 48 + len(body)
        body += b''.join(initial)
        frame_offset = 48 + len(body)
        for frame in frames:
            body += len(frame).to_bytes(2, 'big') + b''.join(frame)
        header = (b'SGUB' + bytes([4, 16, flags, 0]) + u32(len(frames)) + u32(len(pools))
                  + u32(len(initial)) + u32(directory) + u32(initial_offset)
                  + u32(frame_offset) + u32(48 + len(body)) + (48).to_bytes(2, 'big')
                  + bytes([len(cards), 0]) + u32(period) + u32(0))
        return header + bytes(body)

    def test_sgub_v4_timer_frames_drive_si22_and_3hs816_card(self):
        def write(target, address, value):
            return bytes([0, target]) + address.to_bytes(4, 'big') + bytes([value])

        def copy(target, address, pool, length):
            return (bytes([2, target]) + address.to_bytes(4, 'big') + pool.to_bytes(2, 'big')
                    + (0).to_bytes(4, 'big') + length.to_bytes(4, 'big'))

        card = self.build_3hs816_card()
        sources = [ROOT / 'sol/cpt32/sgu_music_driver.c'] + [
            ROOT / 'sdk/cpt32/src' / name for name in ('sgub.c', 'irqc.c', 'pcg.c')]
        image = self.work / 'driver.wax'
        self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include', '-O1', '-o', image)
        # Ten 120 Hz frames: each writes its number to SGU0 wave RAM, the
        # 34SI22 volume register and the 3HS816 (slot 2) ch3 frequency.
        # Eight VSyncs reach at most frame 9, so the stream ends (34SI22
        # stopped) only if the timer, not VSync, drives the frames.
        pcm = bytes([0x80, 0xff, 0x00, 0x80] * 64)
        frames = []
        for number in range(1, 11):
            frame = [write(0, 0x000, number), write(11, 0x0d, number),
                     write(5, 0x0c1, number)]
            if number == 1:
                frame += [write(11, a, v) for a, v in (
                    (0x00, 0), (0x01, 0x10), (0x02, 0), (0x03, 0), (0x04, 0x11), (0x05, 0),
                    (0x0e, 15), (0x21, 0), (0x0c, 0x01))]
                frame.append(write(5, 0x0de, 1))  # ch3 gate: key-on
            frames.append(frame)
        stream = self.sgub_v4(400_000, [(2, 0x4F8, b'3HS816\x01', 0, 0)], [(2, pcm)],
                              [copy(2, 0x1000, 0, len(pcm))], frames)
        song = self.work / 'song.sgub'
        song.write_bytes(stream)

        def run(config, *expectations):
            (self.work / 'config.yaml').write_text(config, encoding='utf-8')
            args = [str(self.harness), str(image), '--cpu', 'pipeline',
                    '--music-stream', str(song), '--frames', '8', '--allow-running',
                    '--irq-drain-cycles', '40000000']
            # Checked after the last frame: the testbench's startup budget
            # already spans many timer periods but no VSync.
            for expectation in expectations:
                args += ['--expect-final-mem-u8', expectation]
            return subprocess.run(args, cwd=self.work, capture_output=True, text=True,
                                  timeout=180)

        installed = f'expansion_card:\n  - slot: 2\n    package: "{card.as_posix()}"\n'
        result = run(installed,
                     '0x80020000=10',      # last frame reached SGU0
                     '0x8002200D=10',      # and the 34SI22 volume register
                     '0xA40000C1=10',      # and the card in slot 2
                     '0xA40000DE=1',       # gate stored
                     '0x8002200C=0',       # end of stream stopped the 34SI22
                     '0x18001001=255')     # PCM pool copied to shared RAM
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('PASS:', result.stdout)
        # The card is in another slot: the driver stops before any write.
        moved = installed.replace('slot: 2', 'slot: 1')
        result = run(moved, '0x18001001=0', '0x8002200D=0', '0xA20000C1=0')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_sgub_v4_furnace_mix_plays_si22_and_3hs816(self):
        # Furnace export (test/sgub/v4_check.py "mix"): S3W2 PCM + 34SI22 +
        # 3HS816 in slot 0, A4 on each from stream frame 6, VSync frames.
        card = self.build_3hs816_card()
        sources = [ROOT / 'sol/cpt32/sgu_music_driver.c'] + [
            ROOT / 'sdk/cpt32/src' / name for name in ('sgub.c', 'irqc.c', 'pcg.c')]
        image = self.work / 'driver.wax'
        self.driver(*sources, '-I', ROOT / 'sdk/cpt32/include', '-O1', '-o', image)
        (self.work / 'config.yaml').write_text(
            f'expansion_card:\n  - slot: 0\n    package: "{card.as_posix()}"\n', encoding='utf-8')

        def run(frames, *expectations):
            args = [str(self.harness), str(image), '--cpu', 'pipeline',
                    '--music-stream', str(ROOT / 'tests/fixtures/furnace_v4_mix.sgub'),
                    '--frames', str(frames), '--allow-running', '--irq-drain-cycles', '40000000']
            for expectation in expectations:
                args += ['--expect-final-mem-u8', expectation]
            result = subprocess.run(args, cwd=self.work, capture_output=True, text=True, timeout=180)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        run(8,
            # 34SI22 bank after the S3W2 PCM (0x1010..0x2010), pointers
            # relocated, channel A playing (status 1).
            '0x18001011=64', '0x80022001=16', '0x80022002=16',
            '0x80022004=32', '0x80022005=16', '0x8002200C=1',
            # 3HS816 ch0: neutral feedback from the reset snapshot, 440 Hz, gate on.
            '0xA000001F=128', '0xA0000000=1', '0xA0000001=184', '0xA000001E=1')
        # The one-shot sample has finished: status 3, sticky PLAY_A_DONE.
        run(30, '0x8002200C=3', '0x80022020=16')

    def test_irq_drain_rejects_handler_that_never_returns(self):
        source = self.work / 'stuck-irq.c'
        source.write_text('''
#include <cpt32/cpu.h>
#include <stdint.h>
void irqc_dispatch(void) { for (;;) {} }
int main(void) {
    *(volatile uint16_t *)0xFFFF0044u = 1;
    for (;;) cpt32_halt();
}
''')
        image = self.work / 'stuck-irq.wax'
        self.driver(source, '-I', ROOT / 'sdk/cpt32/include', '-o', image)
        for cpu in ('scalar', 'pipeline'):
            with self.subTest(cpu=cpu):
                result = subprocess.run(
                    [str(self.harness), str(image), '--cpu', cpu,
                     '--frames', '1', '--irq-drain-cycles', '800000',
                     '--allow-running', '--skip-render-checks'],
                    cwd=self.work, capture_output=True, text=True, timeout=120)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('IRQ did not return within 800000 extra cycles', result.stderr)

    def test_fastcc_indirect_call_with_byval_and_wide_result(self):
        source = self.ir('''
%Pair = type { i32, i32 }
@pair = global %Pair { i32 6, i32 7 }
define internal fastcc i64 @helper(ptr byval(%Pair) %pair, i64 %base) {
  %a = load i32, ptr %pair
  %p = getelementptr %Pair, ptr %pair, i32 0, i32 1
  %b = load i32, ptr %p
  store i32 99, ptr %pair
  %product = mul i32 %a, %b
  %wide = zext i32 %product to i64
  %result = add i64 %base, %wide
  ret i64 %result
}
define i32 @main() {
  %target = select i1 true, ptr @helper, ptr @helper
  %result = call fastcc i64 %target(ptr byval(%Pair) @pair, i64 4294967296)
  %correct = icmp eq i64 %result, 4294967338
  %original = load i32, ptr @pair
  %private = icmp eq i32 %original, 6
  %ok = and i1 %correct, %private
  %answer = select i1 %ok, i32 42, i32 1
  ret i32 %answer
}
''')
        image = self.work / 'indirect-fastcc.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)
        self.execute(image, 42, 'pipeline')

    def test_other_calling_conventions_and_musttail_rejected(self):
        for convention, modifier in (('coldcc', ''), ('fastcc', 'musttail ')):
            with self.subTest(convention=convention, modifier=modifier):
                source = self.ir(f'''
define {convention} i32 @helper() {{ ret i32 42 }}
define {convention} i32 @main() {{
  %r = {modifier}call {convention} i32 @helper()
  ret i32 %r
}}
''')
                result = self.driver(source, '-o', self.work / 'bad.wax', success=False)
                self.assertIn('convention', result.stderr)

    def test_phi_parallel_copy_on_backedge(self):
        source = self.ir('''
define i32 @main() {
entry:
  br label %loop
loop:
  %a = phi i32 [ 1, %entry ], [ %b, %body ]
  %b = phi i32 [ 2, %entry ], [ %a, %body ]
  %n = phi i32 [ 0, %entry ], [ %next, %body ]
  %again = icmp ult i32 %n, 5
  br i1 %again, label %body, label %done
body:
  %next = add i32 %n, 1
  br label %loop
done:
  %tens = mul i32 %a, 10
  %result = add i32 %tens, %b
  ret i32 %result
}
''')
        image = self.work / 'phi.wax'
        self.driver(source, '-o', image)
        self.execute(image, 21)
        self.execute(image, 21, 'pipeline')

    def test_register_allocated_values_survive_calls_spills_and_longjmp(self):
        # SSA values in R13..R27 (backend.allocate_registers): callee-saved
        # across calls and recursion, spilled when more than 15 are live, not
        # kept in registers across setjmp/longjmp; also narrow signed values,
        # negative constant GEP indices and indirect calls.
        self.run_c(r"""
#include <stdint.h>
typedef int jmp_buf[3];
int setjmp(jmp_buf);
void longjmp(jmp_buf, int);
static jmp_buf env;
static volatile int sink;
__attribute__((noinline)) static uint32_t mix(uint32_t depth, uint32_t a, uint32_t b) {
    uint32_t x = a * 3u + b, y = a ^ (b << 2), z = depth * 7u;
    if (depth) x += mix(depth - 1, y, z);
    return x + y + z + a + b;
}
static uint32_t mix_ref(uint32_t depth, uint32_t a, uint32_t b) {
    uint32_t total = 0, carry = 1;
    uint32_t xs[16], ys[16], zs[16], as[16], bs[16];
    for (uint32_t d = depth + 1; d-- > 0;) {
        uint32_t i = depth - d;
        as[i] = a; bs[i] = b; xs[i] = a * 3u + b; ys[i] = a ^ (b << 2); zs[i] = d * 7u;
        a = ys[i]; b = zs[i];
    }
    for (uint32_t i = depth + 1; i-- > 0;) {
        uint32_t x = xs[i] + (i == depth ? 0 : total);
        total = x + ys[i] + zs[i] + as[i] + bs[i];
    }
    (void)carry;
    return total;
}
__attribute__((noinline)) static uint32_t many(volatile uint32_t *in) {
    uint32_t v[20];
    for (int i = 0; i < 20; i++) v[i] = in[i];
    uint32_t a0 = v[0], a1 = v[1], a2 = v[2], a3 = v[3], a4 = v[4], a5 = v[5], a6 = v[6], a7 = v[7],
             a8 = v[8], a9 = v[9], a10 = v[10], a11 = v[11], a12 = v[12], a13 = v[13], a14 = v[14],
             a15 = v[15], a16 = v[16], a17 = v[17], a18 = v[18], a19 = v[19];
    for (int r = 0; r < 3; r++) {
        sink = r;
        a0 += a19; a1 += a0; a2 += a1; a3 += a2; a4 += a3; a5 += a4; a6 += a5; a7 += a6;
        a8 += a7; a9 += a8; a10 += a9; a11 += a10; a12 += a11; a13 += a12; a14 += a13;
        a15 += a14; a16 += a15; a17 += a16; a18 += a17; a19 += a18;
    }
    return a0 ^ a3 ^ a7 ^ a11 ^ a15 ^ a19 ^ (a5 + a9 + a13 + a17);
}
static uint32_t many_ref(void) {
    uint32_t a[20];
    for (int i = 0; i < 20; i++) a[i] = (uint32_t)(i * 2654435761u);
    for (int r = 0; r < 3; r++) {
        a[0] += a[19];
        for (int i = 1; i < 20; i++) a[i] += a[i - 1];
    }
    return a[0] ^ a[3] ^ a[7] ^ a[11] ^ a[15] ^ a[19] ^ (a[5] + a[9] + a[13] + a[17]);
}
__attribute__((noinline)) static void deep(int n) { if (n) deep(n - 1); else longjmp(env, 7); sink = n; }
static int narrow(volatile int8_t *p, volatile int16_t *q) {
    int8_t a = p[0], b = p[1];
    int16_t c = q[0], d = q[1];
    return (a < b) + 2 * (c / d == -3) + 4 * ((int8_t)(a + b) == -126) + 8 * (c % d == -2);
}
static uint32_t twice(uint32_t v) { return v * 2u; }
int main(void) {
    static volatile uint32_t in[20];
    for (int i = 0; i < 20; i++) in[i] = (uint32_t)(i * 2654435761u);
    if (mix(9, 5, 11) != mix_ref(9, 5, 11)) return 1;
    if (many(in) != many_ref()) return 2;
    volatile uint32_t keep = 12345;
    uint32_t live = keep * 3u;
    int jumped = setjmp(env);
    if (jumped == 0) { sink = (int)live; deep(4); return 3; }
    if (jumped != 7 || live != 37035u) return 4;
    static volatile int8_t bytes[2] = {-100, -26};
    static volatile int16_t halves[2] = {-20, 6};
    if (narrow(bytes, halves) != 1 + 2 + 4 + 8) return 5;
    static uint32_t table[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint32_t *p = &table[6];
    if (p[-3] + p[1] != 12) return 6;
    uint32_t (*volatile fn)(uint32_t) = twice;
    uint32_t before = keep;
    if (fn(before) + before != 37035u) return 7;
    return 42;
}
""", name='regalloc')

    def test_long_forward_jump_and_relocated_image(self):
        # Side effects keep the unreachable-by-branch block large. The taken
        # branch must jump beyond signed16 bytes without executing its stores.
        stores = '\n'.join('  store volatile i32 1, ptr @flag' for _ in range(1800))
        source = self.ir('''
@flag = global i32 0
define i32 @main() {
entry:
  %flag = load volatile i32, ptr @flag
  %skip = icmp eq i32 %flag, 0
  br i1 %skip, label %done, label %large
large:
''' + stores + '''
  br label %done
done:
  %result = load volatile i32, ptr @flag
  ret i32 %result
}
''')
        image = self.work / 'long.wax'
        self.driver(source, '--origin', '0x20000', '-o', image)
        self.execute(image, 0)
        self.execute(image, 0, 'pipeline')

    def test_i1_switch_true_and_false_cases(self):
        source = self.ir('''
define i32 @choose(i1 %value) {
entry:
  switch i1 %value, label %default [
    i1 true, label %yes
    i1 false, label %no
  ]
yes:
  ret i32 42
no:
  ret i32 17
default:
  ret i32 0
}
define i32 @main() {
entry:
  %yes = call i32 @choose(i1 true)
  %no = call i32 @choose(i1 false)
  %ok = icmp eq i32 %no, 17
  br i1 %ok, label %finish, label %fail
finish:
  ret i32 %yes
fail:
  ret i32 0
}
''')
        image = self.work / 'bool-switch.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)

    def test_names_are_not_abi_or_memory_attributes(self):
        source = self.ir('''
@atomic = global i32 42
define i32 @acc(i32 %x) {
  %result = add i32 %x, 1
  ret i32 %result
}
define i32 @byref(i32 %nest) {
  ret i32 %nest
}
define i32 @main() {
  %sum = call i32 @acc(i32 41)
  %same = call i32 @byref(i32 %sum)
  %loaded = load i32, ptr @atomic
  %ok = icmp eq i32 %same, %loaded
  %result = select i1 %ok, i32 %same, i32 0
  ret i32 %result
}
''')
        image = self.work / 'reserved-names.wax'
        self.driver(source, '-o', image)
        self.execute(image, 42)

    def test_incompatible_module_layouts_rejected_before_link(self):
        aligned = self.work / 'aligned.ll'
        packed = self.work / 'packed.ll'
        aligned.write_text('target datalayout = "E-p:32:32-i64:64-n32-S64"\n'
                           'target triple = "mips-unknown-none"\n'
                           'define i32 @main() { ret i32 42 }\n')
        packed.write_text('target datalayout = "E-p:32:32-i64:32-n32-S64"\n'
                          'target triple = "mips-unknown-none"\n'
                          '@object = global { i8, i64 } { i8 0, i64 42 }\n')
        result = self.driver(aligned, packed, '-o', self.work / 'bad.wax', success=False)
        self.assertIn('data layout differs', result.stderr)

    def test_undefined_external_diagnosed(self):
        source = self.ir('''
declare i32 @missing(i32)
define i32 @main() {
  %r = call i32 @missing(i32 3)
  ret i32 %r
}
''')
        result = self.driver(source, '-o', self.work / 'bad.wax', success=False)
        self.assertIn('missing', result.stderr)

    def test_c_defines_includes_and_ir_assembly_roundtrip(self):
        includes = self.work / 'include path'
        includes.mkdir()
        (includes / 'value.h').write_text('int supplied(void);\n')
        source = self.work / 'custom.c'
        source.write_text('#include <value.h>\n'
                          'int supplied(void) { return VALUE; }\n'
                          'int main(void) { return supplied(); }\n')
        linked = self.work / 'linked.ll'
        self.driver(source, '-I', includes, '-DVALUE=42', '--emit-llvm', '-o', linked)
        assembly = self.work / 'program.a'
        self.driver(linked, '-S', '-o', assembly)
        image = self.work / 'reassembled.wax'
        result = subprocess.run(
            [sys.executable, str(ROOT / 'tools/asm/asm.py'), str(assembly),
             '-o', str(image)], cwd=self.work, capture_output=True, text=True,
            timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.execute(image, 42)


    def test_cmake_library_and_header_rebuild(self):
        cmake = shutil.which('cmake')
        self.assertIsNotNone(cmake, 'Install CMake 3.20+')
        ninja = shutil.which('ninja')
        if not ninja:
            import ninja as ninja_package
            ninja = str(Path(ninja_package.BIN_DIR) / ('ninja.exe' if os.name == 'nt' else 'ninja'))
        source = self.work / 'cmake project'
        source.mkdir()
        (source / 'include path').mkdir()
        header = source / 'include path' / 'value.h'
        header.write_text('#define EXTRA 2\n')
        (source / 'logic.c').write_text('#include <value.h>\nint value(void) { return BASE + EXTRA; }\n')
        (source / 'main.c').write_text('int value(void);\nint main(void) { return value(); }\n')
        module = (HERE / 'cmake/SRC32.cmake').as_posix()
        (source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.20)\n'
            'project(dependency_check LANGUAGES NONE)\n'
            f'include("{module}")\n'
            'src32_add_library(logic SOURCES logic.c INCLUDE_DIRECTORIES "include path" DEFINITIONS BASE=40)\n'
            'src32_add_executable(program SOURCES main.c LIBRARIES logic)\n')
        build = self.work / 'build path'

        def run(*args):
            result = subprocess.run(list(map(str, args)), cwd=self.work,
                                    capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return result

        run(cmake, '-S', source, '-B', build, '-G', 'Ninja',
            f'-DCMAKE_MAKE_PROGRAM={ninja}',
            f'-DSRC32_PYTHON_EXECUTABLE={sys.executable}', f'-DSRC32_CLANG={self.clang}')
        run(cmake, '--build', build, '--target', 'program')
        self.execute(build / 'program.wax', 42)
        # Change semantics, not merely timestamps: rebuilt image must return 43.
        header.write_text('#define EXTRA 3\n')
        run(cmake, '--build', build, '--target', 'program')
        self.execute(build / 'program.wax', 43)

    def test_wrong_endianness_diagnosed(self):
        source = self.work / 'little.ll'
        source.write_text('target datalayout = "e-p:32:32"\n'
                          'define i32 @main() { ret i32 0 }\n')
        self.driver(source, '-o', self.work / 'bad.wax', success=False)

    def test_invalid_ir_diagnosed(self):
        source = self.ir('define i32 @main() { ret i8 0 }\n')
        self.driver(source, '-o', self.work / 'bad.wax', success=False)

    def test_duplicate_definitions_diagnosed(self):
        first = self.ir('define i32 @main() { ret i32 0 }\n', 'first.ll')
        second = self.ir('define i32 @main() { ret i32 1 }\n', 'second.ll')
        self.driver(first, second, '-o', self.work / 'bad.wax', success=False)


if __name__ == '__main__':
    unittest.main()
