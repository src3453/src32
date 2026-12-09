"""The objects chibicc writes itself (-c) are byte for byte what asm.py makes of
its assembly (-S): doc/spec_Foundation_cc.md §2.1.

    python -m unittest discover -s tools/chibicc

Needs a host C compiler (CC, CLANG, clang or gcc); skips without one.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "foundation/lib/cc"))
import cc  # noqa: E402
import build as sdk  # noqa: E402
from asm import Assembler  # noqa: E402  (cc puts tools/asm on the path)

# Every kind of data word and symbol reference: other units, this unit, an
# addend of either sign, a computed goto.
SYMBOLS = '''
extern int other[];
extern void external(int);
static char text[] = "bytes, a few more than one line of .DB holds";
int zero[3];
short odd[3] = {1, -2, 3};
static int local[4] = {1, 2};
struct { int *a, *b, *c; char *d; void (*f)(int); } table = {other + 2, local + 1, &other[-1], text, external};
int f(int n) {
    static void *labels[] = {&&one, &&two};
    goto *labels[n & 1];
one:
    external(local[n] + other[n]);
    return 1;
two:
    return zero[0] + odd[1];
}
'''


# Every float operation chibicc can emit as an Extension F instruction.
FPU = '''
#ifndef __SRC32_FPU__
#error __SRC32_FPU__ is not defined
#endif
volatile float a = 7.5f, b = -2.0f, zero = 0.0f;
volatile int i = -3;
volatile unsigned u = 3000000000u;
int main(void) {
    float x = a, y = b;
    if (x + y != 5.5f) return 1;
    if (x - y != 9.5f) return 2;
    if (x * y != -15.0f) return 3;
    if (x / y != -3.75f) return 4;
    if (x == y || !(x != y) || x < y || !(y < x) || x <= y || !(y <= x)) return 5;
    float nan = zero / zero;
    if (nan == nan || !(nan != nan) || nan < x || nan >= x) return 6;
    if ((int)x != 7 || (int)y != -2 || (unsigned)x != 7u || (char)x != 7) return 7;
    if ((float)i != -3.0f || (float)u != 3000000000.0f || (unsigned)(float)u != u) return 8;
    return 42;
}
'''


def far_program():
    """Branches of every kind whose targets are out of the i16 range: forward
    and backward, conditional or not, and some that only go out of range once
    the trampolines in between have grown."""
    body = "".join(f"x += y * {i}; " for i in range(900))  # about 29 KiB of code
    near = "".join(f"if (x == {i}) y = {i}; " for i in range(300))
    return f'''
int external(int);
int forward(int x, int y) {{
    if (x) {{ {body} {near} {body} }} else {{ y = external(y); }}
    return x + y;
}}
int backward(int x, int y) {{
    do {{ {body} {near} }} while (x < 100);
again:
    {body}
    if (y--) goto again;
    return forward(x, y);
}}
int calls(int x) {{ return forward(x, x) + backward(x, x); }}
''' + "".join(f"int pad{i}(int x, int y) {{ {body} return x; }}\n" for i in range(3)) + '''
int far_calls(int x) { return forward(x, 1) + external(x); }
'''


class ObjectTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            cls.compiler = cc.build_compiler()
        except cc.CompileError as error:
            raise unittest.SkipTest(str(error))
        cls.temp = tempfile.TemporaryDirectory(prefix="chibicc-object-")
        cls.work = Path(cls.temp.name)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def check(self, name, source, flags=(), unit="u"):
        """Returns the assembly and the object after comparing them."""
        text_path = self.work / f"{name}.a"
        object_path = self.work / f"{name}.o"
        text = cc.compile_unit(self.compiler, source, unit, text_path, list(flags))
        cc.compile_unit_object(self.compiler, source, unit, object_path, list(flags))
        assembler = Assembler(object_mode=True)
        assembler.assemble(text)
        expected, actual = assembler.object_file(), object_path.read_bytes()
        self.assertEqual(len(actual), len(expected), name)
        self.assertTrue(actual == expected, f"{name}: the objects differ")
        return text, assembler

    def write(self, name, program):
        path = self.work / f"{name}.c"
        path.write_text(program, encoding="utf-8", newline="\n")
        return path

    def test_symbols_and_data(self):
        self.check("symbols", self.write("symbols", SYMBOLS))

    def test_fpu_instructions(self):
        text, _ = self.check("fpu", self.write("fpu", FPU))
        for mnemonic in ("FADD", "FSUB", "FMUL", "FDIV", "FEQ", "FLT", "FLE", "FFTS", "FFTU", "FSTF", "FUTF"):
            self.assertRegex(text, rf"(?m)^    {mnemonic} R")
        self.assertNotIn("sf3", text)
        software = self.write("soft", "float f(float a, float b) { return a + b; }\n")
        text, _ = self.check("soft", software, ("--no-fpu",))
        self.assertNotIn("FADD", text)
        self.assertIn("__addsf3", text)

    def test_empty_unit(self):
        self.check("empty", self.write("empty", "extern int x;\n"))

    def test_far_branches(self):
        _, assembler = self.check("far", self.write("far", far_program()))
        # The branches asm sent through a trampoline, forward and backward.
        far = {words[0] for words in (line.text.split() for line in assembler.lines)
               if len(words) > 1 and words[-1].startswith("__solc_far_tramp_")
               and not words[-1].endswith("_end")}
        self.assertEqual(far, {"BEQ", "BNE", "JMP", "JAL"})

    def test_sdk_units(self):
        include = self.work / "include"
        sdk.install_headers(include)
        flags = ["--no-fpu", "-I", str(include), "-I", str(sdk.FOUNDATION / "lib/fnd")]
        units = [(source.stem if source.parent.name == "libc" else f"fnd_{source.stem}", source, flags)
                 for source in (*sdk.LIBFND, *sdk.LIBC)]
        units += cc.runtime_sources()

        def check(item):
            index, (name, source, extra) = item
            self.check(f"sdk_{name}", source, extra, unit=f"R{index}")

        with ThreadPoolExecutor(max_workers=8) as pool:
            list(pool.map(check, enumerate(units)))

    def test_inline_assembly_needs_text(self):
        source = self.write("inline", 'void f(void) { asm("NOP"); }\n')
        text = cc.compile_unit(self.compiler, source, "u", self.work / "inline.a", [])
        self.assertIn("    NOP\n", text)
        output = self.work / "inline.o"
        result = subprocess.run([str(self.compiler), "-c", "-o", str(output), str(source)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("inline assembly", result.stderr)
        self.assertFalse(output.exists(), "a failed compilation left an object")

    def test_undefined_static(self):
        source = self.write("undefined", "static int g(void); int f(void) { return g(); }\n")
        output = self.work / "undefined.o"
        result = subprocess.run([str(self.compiler), "-c", "-o", str(output), str(source)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("undefined symbol", result.stderr)
        self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
