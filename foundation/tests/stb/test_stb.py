"""libstb (WAL "stb", foundation/lib/stb): generated files, libm, and every
library called in Foundation compared with the unmodified stb on the host.

    python -m unittest discover -s foundation/tests/stb -v

Needs Clang (CLANG overrides) and src32_testbench (SRC32_TESTBENCH).
"""
import ctypes
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LIB = ROOT / "foundation/lib/stb"
sys.path.insert(0, str(LIB))
import gen_abi  # noqa: E402

CLANG = os.environ.get("CLANG") or shutil.which("clang")
if not CLANG and Path("C:/Program Files/AMD/ROCm/6.4/bin/clang.exe").exists():
    CLANG = "C:/Program Files/AMD/ROCm/6.4/bin/clang.exe"
EXE = ".exe" if os.name == "nt" else ""


def find_testbench():
    if os.environ.get("SRC32_TESTBENCH"):
        return Path(os.environ["SRC32_TESTBENCH"])
    for profile in ("release", "debug"):
        candidate = ROOT / "target" / profile / ("src32_testbench" + EXE)
        if candidate.is_file():
            return candidate
    return None


def run(command, cwd=None, timeout=900):
    result = subprocess.run(list(map(str, command)), cwd=cwd, capture_output=True,
                            text=True, encoding="utf-8", errors="replace", timeout=timeout)
    if result.returncode:
        raise AssertionError(result.stdout[-4000:] + result.stderr[-4000:])
    return result.stdout


def tiny_font():
    """A TrueType font with a space-less cmap: only 'A', one contour with a curve."""
    glyph = struct.pack(">hhhhh", 1, 100, 0, 900, 800)
    glyph += struct.pack(">HH", 3, 0)  # one contour of 4 points, no instructions
    glyph += bytes([1, 1, 0, 1])  # the third point is off the curve; 16-bit deltas
    glyph += struct.pack(">4h", 100, 800, -150, -250)
    glyph += struct.pack(">4h", 0, 0, 800, -100)
    glyph += bytes(-len(glyph) % 4)
    head = struct.pack(">IIIIHHqqhhhhHHhhh", 0x10000, 0x10000, 0, 0x5F0F3CF5, 0, 1000, 0, 0,
                       100, 0, 900, 800, 0, 8, 2, 0, 0)
    hhea = struct.pack(">IhhhHhhhhhhhhhhhH", 0x10000, 800, -200, 90, 1000, 0, 0, 900, 1, 0, 0, 0, 0, 0, 0, 0, 2)
    cmap4 = struct.pack(">HHHHHHH", 4, 32, 0, 4, 4, 1, 0)
    cmap4 += struct.pack(">HHHHH", 65, 0xFFFF, 0, 65, 0xFFFF)
    cmap4 += struct.pack(">hhHH", -64, 1, 0, 0)
    tables = {
        b"cmap": struct.pack(">HHHHI", 0, 1, 3, 1, 12) + cmap4,
        b"glyf": glyph,
        b"head": head,
        b"hhea": hhea,
        b"hmtx": struct.pack(">HhHh", 500, 0, 1000, 100),
        b"loca": struct.pack(">HHH", 0, 0, len(glyph) // 2),
        b"maxp": struct.pack(">IH", 0x00005000, 2),
    }
    offset = 12 + 16 * len(tables)
    directory, body = b"", b""
    for tag, data in sorted(tables.items()):
        directory += struct.pack(">4sIII", tag, 0, offset + len(body), len(data))
        body += data + bytes(-len(data) % 4)
    return struct.pack(">IHHHH", 0x10000, len(tables), 64, 2, len(tables) * 16 - 64) + directory + body


def array(name, data):
    return f"static const unsigned char {name}[] = {{{','.join(map(str, data))}}};\n"


class GeneratedTests(unittest.TestCase):
    def test_abi_files_are_up_to_date(self):
        for path, content in gen_abi.generate().items():
            with self.subTest(path=path.name):
                self.assertEqual(path.read_text(encoding="utf-8"), content, "run foundation/lib/stb/gen_abi.py")


@unittest.skipUnless(CLANG, "Clang required")
class LibmTests(unittest.TestCase):
    def test_against_host(self):
        with tempfile.TemporaryDirectory(prefix="stb-libm-") as directory:
            path = Path(directory) / ("libm.dll" if os.name == "nt" else "libm.so")
            # compat/math.h declares sqrt and fmod, which the host libm provides.
            command = [CLANG, "-shared", "-O1", "-fno-builtin", "-I", LIB / "compat", LIB / "libm.c", "-o", path]
            names = ["floor", "ceil", "exp", "log", "sin", "cos", "acos", "pow", "ldexp", "frexp"]
            if os.name == "nt":
                for name in names:
                    command += ["-Xlinker", "/export:stb_" + name]
            else:
                command += ["-fPIC", "-lm"]
            run(command)
            lib = ctypes.CDLL(str(path))
            d, i = ctypes.c_double, ctypes.c_int

            def function(name, *types):
                f = getattr(lib, "stb_" + name)
                f.argtypes, f.restype = types, d
                return f

            def close(got, want, what):
                if math.isinf(want) or want == 0:
                    self.assertAlmostEqual(got, want, delta=1e-15, msg=what)
                else:
                    self.assertLess(abs(got - want) / abs(want), 1e-12, f"{what}: {got!r} != {want!r}")

            values = [0.0, 1e-9, 0.25, 0.5, 0.999, 1.0, 1.5, 2.0, 3.7, 10.0, 100.5, 700.0]
            values += [-v for v in values]
            for name in ("floor", "ceil", "exp", "sin", "cos"):
                f = function(name, d)
                for x in values:
                    close(f(x), float(getattr(math, name)(x)), f"{name}({x})")
            for x in values:
                if x > 0:
                    close(function("log", d)(x), math.log(x), f"log({x})")
                if -1 <= x <= 1:
                    close(function("acos", d)(x), math.acos(x), f"acos({x})")
            power = function("pow", d, d)
            for x in (0.1, 0.5, 1.5, 2.0, 7.0, 255.0):
                for y in (-3.0, -0.5, 1 / 3, 1 / 2.2, 2.0, 2.4, 12.0):
                    close(power(x, y), math.pow(x, y), f"pow({x}, {y})")
            self.assertEqual(power(3.0, 5.0), 243.0)
            self.assertEqual(power(-8.0, 3.0), -512.0)
            self.assertEqual(function("ldexp", d, i)(0.75, 12), 3072.0)
            exponent = i()
            f = function("frexp", d, ctypes.POINTER(i))
            self.assertEqual((f(3072.0, ctypes.byref(exponent)), exponent.value), (0.75, 12))
            if os.name == "nt":
                import _ctypes
                _ctypes.FreeLibrary(lib._handle)


@unittest.skipUnless(CLANG and find_testbench(), "Clang and src32_testbench required")
class GuestTests(unittest.TestCase):
    def test_every_library_in_foundation(self):
        bench = find_testbench().resolve()
        with tempfile.TemporaryDirectory(prefix="stb-guest-") as directory:
            work = Path(directory)
            (work / "fixtures.h").write_text(
                array("font_data", tiny_font()) + array("ogg_data", (HERE / "tone.ogg").read_bytes()),
                encoding="utf-8")
            # extra.c includes <stdlib.h> and the vendored writer: the host's libc is fine there.
            host = work / ("host" + EXE)
            run([CLANG, "-O1", "-ffp-contract=off", "-w", "-D_CRT_SECURE_NO_WARNINGS", "-I", work,
                 "-I", HERE, "-I", LIB, "-I", LIB / "vendor", HERE / "host.c", "-o", host,
                 *([] if os.name == "nt" else ["-lm"])])
            run([host, work / "expected.h"])

            # The kernel stops the machine (R1 = 42) at 1.5 ticks per frame, before the frames run out.
            frames = int(os.environ.get("STB_TEST_FRAMES", "6000"))
            build = [sys.executable, ROOT / "foundation/boot/build.py", work / "image", "--clang", CLANG,
                     "--commands", "", "--libs", "stb", "--cache-dir", work / "cache",
                     "--stop-ticks", str(frames * 3 // 2)]
            run(build)
            lib = work / "image/root/lib"
            (work / "bin").mkdir()
            run([sys.executable, ROOT / "tools/llvm-src32/driver.py", "--clang", CLANG, HERE / "guest.c",
                 "-I", ROOT / "foundation/include", "-I", ROOT / "foundation/include/stb-nolibc",
                 "-I", ROOT / "sdk/cpt32/include", "-I", work, "-I", HERE,
                 "-O1", "--wax3", "--page-align", "--pie", "--user-stack-size", "0x10000", "--image-id", "stbtest",
                 "--import-wal", lib / "fnd.1.wal", "--import-wal", lib / "stb.1.wal",
                 "-o", work / "bin/stbtest.wax"])
            run([*build, "--bin-dir", work / "bin"])
            shutil.copyfile(work / "image/foundation.img", work / "disk.img")
            (work / "config.yaml").write_text(
                'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
                'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n',
                encoding="utf-8")
            output = run([bench, work / "image/foundation.wax", "42", "--cpu", "cached", "--frames", str(frames),
                          "--dump-pcg", "--type", "30=stbtest\\n"], cwd=work)
            screen = output[output.find("PCG SCREEN BEGIN"):]
            self.assertIn("STB PASS", screen)


if __name__ == "__main__":
    unittest.main()
