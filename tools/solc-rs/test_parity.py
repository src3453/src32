"""The Rust solc and asm (tools/solc-rs) produce what the Python tools produce.

    python -m unittest discover -s tools/solc-rs

Inputs are every .sol and .a file of the repository and every string literal of
the Python compiler, VM and assembler tests (most are programs; the rest check
that both reject them). Needs Cargo; skips without it.
"""
import ast
import contextlib
import io
import logging
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
for name in ("solc", "asm", "wax"):
    sys.path.insert(0, str(ROOT / "tools" / name))

from asm import Assembler  # noqa: E402
from sol_compiler import compile_to_src32_asm  # noqa: E402
from wax import pack  # noqa: E402

SOL_TESTS = ["tools/solc/test_sol_compiler.py", "tools/solc/test_sol_vm.py",
             "tools/solc/test_sol_foundation.py", "tools/solc/test_softfloat.py"]
ASM_TESTS = ["tools/asm/test_asm.py"]
SKIP_DIRS = {"target", "node_modules", ".git"}
# The Rust stack depth check is a different algorithm, so only the failure has
# to match, not the message.
logging.disable(logging.WARNING)


def literals(files):
    found = {}
    for name in files:
        for node in ast.walk(ast.parse((ROOT / name).read_text(encoding="utf-8"))):
            if isinstance(node, ast.Constant) and isinstance(node.value, str) and node.value.strip():
                found.setdefault(node.value, f"{name}:{node.lineno}")
    return found


def repository(suffix):
    return sorted(p for p in ROOT.rglob("*" + suffix)
                  if not SKIP_DIRS & set(p.relative_to(ROOT).parts) and p.is_file())


def python_assemble(text, path, wax):
    assembler = Assembler(strip=wax, sparse=wax)
    binary = assembler.assemble(text, source=str(path), base_dir=str(path.parent))
    if not wax:
        if assembler.protection is not None:
            raise ValueError(".PROTECTED requires .wax")
        return binary
    if assembler.protection is not None:
        return pack(assembler.image_base, 0, assembler.protected_blocks(), protection=assembler.protection)
    return pack(assembler.image_base, 0, assembler.blocks)


def attempt(function):
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            return function(), None
    except Exception as exc:  # Python reports some bad input as a crash
        return None, f"{type(exc).__name__}: {exc}"


class ParityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not shutil.which("cargo"):
            raise unittest.SkipTest("Cargo is not installed")
        subprocess.run(["cargo", "build", "--release", "--quiet", "--manifest-path",
                        str(HERE / "host/Cargo.toml")], check=True)
        suffix = ".exe" if sys.platform == "win32" else ""
        cls.solc = HERE / "host/target/release" / ("solc" + suffix)
        cls.asm = HERE / "host/target/release" / ("asm" + suffix)
        cls.temp = tempfile.TemporaryDirectory(prefix="solc-parity-")
        cls.work = Path(cls.temp.name).resolve()

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def rust(self, tool, *args):
        result = subprocess.run([str(tool), *map(str, args)], capture_output=True, text=True,
                                encoding="utf-8", timeout=60)
        self.assertIn(result.returncode, (0, 1), f"{args}: {result.stderr}")
        return result

    def compare(self, tool, source, out, expected, error, label, flags=()):
        out.unlink(missing_ok=True)
        result = self.rust(tool, source, "-o", out, *flags)
        if error is not None:
            self.assertNotEqual(result.returncode, 0, f"{label}: only Python failed: {error}")
        else:
            self.assertEqual(result.returncode, 0, f"{label}: only Rust failed: {result.stderr}")
            self.assertEqual(out.read_bytes(), expected, label)
        return result

    def check_sol(self, path, label, foundation=False, **kwargs):
        text = path.read_text(encoding="utf-8")
        if foundation:
            text = '!abi_compat "Foundation"\n' + text
        asm, error = attempt(lambda: compile_to_src32_asm(text, source_path=str(path), **kwargs))
        flags = ["--foundation"] if foundation else []
        if kwargs.get("debug"):
            flags.append("--debug")
        if kwargs.get("use_short_mode") is False:
            flags.append("--no-short-mode")
        if kwargs.get("remove_unused_functions") is False:
            flags.append("--keep-unused-functions")
        self.compare(self.solc, path, self.work / "out.a",
                     None if error else asm.encode(), error, label, flags)
        if error:
            return False
        high = (kwargs.get("org") or 0) >= 1 << 23
        for wax in (True,) if high else (True, False):
            if not wax and ".PROTECTED" not in asm and any(
                    line.startswith(".ORG 0xF") for line in asm.splitlines()):
                continue  # a padded raw image of a high origin
            out = self.work / ("out.wax" if wax else "out.bin")
            image, failure = attempt(lambda: python_assemble(asm, path, wax))
            self.compare(self.solc, path, out, image, failure, f"{label} ({out.suffix})", flags)
        return True

    def test_repository_sources(self):
        paths = repository(".sol")
        self.assertTrue(paths)
        compiled = 0
        for path in paths:
            for options in ({}, {"debug": True, "use_short_mode": False, "remove_unused_functions": False}):
                with self.subTest(path=path.name, options=options):
                    compiled += self.check_sol(path, str(path), **options)
        self.assertGreater(compiled, 10)

    def test_python_test_programs(self):
        compiled = 0
        path = self.work / "t.sol"
        for source, where in literals(SOL_TESTS).items():
            path.write_text(source, encoding="utf-8", newline="\n")
            for foundation in (False, True):
                with self.subTest(where=where, foundation=foundation, source=source[:200]):
                    compiled += self.check_sol(path, where, foundation=foundation)
        self.assertGreater(compiled, 100)

    def test_float_literals(self):
        random.seed(32)
        literals = ["0.0f", "-0.0f", "1.f", ".5f", "1e-45f", "7e-46f", "1.4e-45f", "1.1754943e-38f",
                    "3.4028235e38f", "3.4028234e38f", "16777217.0f", "1.00000005960464477539f",
                    "0.1000000014901161193847656250000001f"]
        for _ in range(600):
            digits = "".join(random.choice("0123456789") for _ in range(random.randint(1, 30)))
            point = random.randint(0, len(digits))
            literals.append(f"{random.choice(['', '-'])}{digits[:point]}.{digits[point:]}"
                            f"e{random.randint(-60, 25)}f")
        path = self.work / "float.sol"
        accepted = []
        for literal in literals:
            if attempt(lambda: compile_to_src32_asm(literal + " drop"))[1] is None:
                accepted.append(literal)
        path.write_text(" drop\n".join(accepted) + " drop\n", encoding="utf-8", newline="\n")
        self.assertTrue(self.check_sol(path, "floats"))
        for literal in ("3.4028236e38f", "1e39f", "inff", "-nanf"):
            path.write_text(literal + " drop", encoding="utf-8")
            with self.subTest(literal=literal):
                self.assertFalse(self.check_sol(path, literal))

    def test_assembler(self):
        sources = [(text, where) for text, where in literals(ASM_TESTS).items()]
        sources += [(p.read_text(encoding="utf-8", errors="replace"), str(p)) for p in repository(".a")]
        path = self.work / "t.a"
        assembled = 0
        for source, where in sources:
            path.write_text(source, encoding="utf-8", newline="\n")
            image, error = attempt(lambda: python_assemble(source, path, True))
            # A padded raw image of a high origin is gigabytes; Rust refuses it.
            high = image is not None and int.from_bytes(image[16:20], "big") >= 1 << 23
            for wax in (True,) if high else (True, False):
                with self.subTest(where=where, wax=wax, source=source[:200]):
                    image, error = attempt(lambda: python_assemble(source, path, wax))
                    self.compare(self.asm, path, self.work / ("a.wax" if wax else "a.bin"),
                                 image, error, where)
                    assembled += error is None
        self.assertGreater(assembled, 20)

    def test_objects(self):
        # Object mode: relocations, externs, the data mark and far trampolines.
        def program(*lines):
            return "".join(line + chr(10) for line in lines)

        body = ["ADDI R1, R1, 1"] * 9000
        sources = [
            program("_main:", "LDIH R1, s", "LDIL R1, s", "JAL _puts", "JMP done", "done:", "JR R31",
                    "; @data", "s:", ".DB 104, 105, 0", "_p:", ".DWORD s+1", ".DWORD _errno",
                    ".DWORD _errno-4", ".DWORD _main"),
            program("_f:", "BEQ R1, R0, _g", "BNE R1, R0, end", *body, "end:", "JMP _h"),
            program("ADDI R1, R0, x", "x:"), program("JAL missing"), program("LDIL R1, missing"),
            program(".ORG 0x10", "NOP"), program("; @data", "; @data"),
            program(".DATA", ".DB x", "x:"), program(".BYTE _x"),
        ]
        path = self.work / "o.a"
        for source in sources:
            path.write_bytes(source.encode())

            def build():
                assembler = Assembler(object_mode=True)
                assembler.assemble(source, source=str(path), base_dir=str(path.parent))
                return assembler.object_file()

            image, error = attempt(build)
            with self.subTest(source=source[:200]):
                self.compare(self.asm, path, self.work / "o.o", image, error, source[:80])

    def test_far_branches(self):
        path = self.work / "far.a"
        body = "    ADDI R1, R1, 1\n" * 9000
        source = f"start:\n    BEQ R1, R0, end\n    JAL end\n    JMP end\n{body}    BNE R1, R0, start\nend:\n    HALT\n"
        path.write_text(source, encoding="utf-8", newline="\n")
        self.compare(self.asm, path, self.work / "far.bin", python_assemble(source, path, False), None, "far")


if __name__ == "__main__":
    unittest.main()
