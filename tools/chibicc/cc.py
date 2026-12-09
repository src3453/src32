#!/usr/bin/env python3
"""Host driver for the SRC32 chibicc: C sources to a bare-metal raw image.

The compiler (chibicc-src32) turns one C file into SRC32 assembly. This script
builds it, compiles every source, joins the assembly after the startup code with
the runtime units it needs and assembles the result with tools/asm/asm.py.

The runtime is a library of assembly units: the 64-bit helpers of rt/ and the
floating-point routines of tools/llvm-src32/runtime/softfloat (Berkeley
SoftFloat, BSD-3-Clause). A unit is linked when it defines a missing symbol.

    python tools/chibicc/cc.py main.c other.c -o program.bin

The image is loaded at address 0 and halts with the result of main in R1.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SOURCES = ("codegen.c", "emit.c", "hashmap.c", "link.c", "main.c", "parse.c", "preprocess.c",
           "strings.c", "tokenize.c", "type.c", "unicode.c")
SOFTFLOAT = ROOT / "tools" / "llvm-src32" / "runtime" / "softfloat"
# The runtime library is linked into --no-fpu programs too, so it must not
# contain Extension F instructions.
SOFTFLOAT_FLAGS = ["--no-fpu", "-I", str(SOFTFLOAT / "port"), "-I", str(SOFTFLOAT / "source" / "8086"),
                   "-I", str(SOFTFLOAT / "source" / "include"),
                   "-DINLINE_LEVEL=0", "-DSOFTFLOAT_ROUND_ODD"]
DEFINITION = re.compile(r"^(_\w+):", re.MULTILINE)
REFERENCE = re.compile(r"(?<![\w.])_\w+")
DEFAULT_STACK_TOP = 0x00800000

sys.path.insert(0, str(ROOT / "tools" / "asm"))
from asm import Assembler  # noqa: E402


class CompileError(Exception):
    pass


def host_cc() -> str:
    for name in (os.environ.get("CC"), os.environ.get("CLANG"), "clang", "gcc", "cc",
                 r"C:\Program Files\LLVM\bin\clang.exe"):
        if name and shutil.which(name):
            return name
    raise CompileError("no host C compiler found (set CC)")


def build_compiler(out_dir: Path | None = None) -> Path:
    """Builds chibicc-src32 for the host, if its sources changed."""
    out_dir = out_dir or ROOT / "target" / "chibicc"
    binary = out_dir / ("chibicc-src32" + (".exe" if os.name == "nt" else ""))
    inputs = [HERE / name for name in (*SOURCES, "chibicc.h")]
    if binary.exists() and binary.stat().st_mtime > max(p.stat().st_mtime for p in inputs):
        return binary
    out_dir.mkdir(parents=True, exist_ok=True)
    command = [host_cc(), "-std=gnu11", "-O1", "-D_CRT_SECURE_NO_WARNINGS", "-Wno-deprecated-declarations",
               "-Wno-switch", "-o", str(binary), *(str(HERE / name) for name in SOURCES)]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        raise CompileError("building chibicc-src32 failed:\n" + result.stderr)
    return binary


def _compile(compiler: Path, source: Path, unit: str, output: Path, flags: list[str]) -> None:
    command = [str(compiler), "-I", str(HERE / "include"), "--unit", unit, *flags, "-o", str(output), str(source)]
    result = subprocess.run(command, capture_output=True, text=True, errors="replace")
    if result.returncode:
        raise CompileError(f"{source}: compilation failed ({result.returncode}):\n{result.stderr}")


def compile_unit(compiler: Path, source: Path, unit: str, output: Path, flags: list[str]) -> str:
    """Writes the assembly of a source to `output` and returns it."""
    _compile(compiler, source, unit, output, flags)
    return output.read_text(encoding="utf-8", errors="replace")


def compile_unit_object(compiler: Path, source: Path, unit: str, output: Path, flags: list[str]) -> None:
    """Writes the object of a source, without an assembly step."""
    _compile(compiler, source, unit, output, ["-c", *flags])


def startup(stack_top: int) -> str:
    # main returns in R1; HALT keeps it there.
    return (f"crt_start:\n    LDIH R28, 0x{stack_top >> 16:04X}\n    LDIL R28, 0x{stack_top & 0xFFFF:04X}\n"
            "    JAL _main\n    HALT\n")


def unit_name(index: int, source: Path) -> str:
    return f"{index}_" + re.sub(r"\W", "_", source.stem, flags=re.ASCII)


def runtime_sources() -> list[tuple[str, Path, list[str]]]:
    """(unit name, source, extra flags). rt.c is one unit per routine, so that a
    program links only the ones it calls: its SRC32_HAVE_ guards drop the rest."""
    sources = [("int64", HERE / "rt" / "int64.c", ["--no-fpu"])]
    rt = SOFTFLOAT / "rt.c"
    routines = re.findall(r"^#ifndef SRC32_HAVE_(\w+)", rt.read_text(encoding="utf-8"), re.MULTILINE)
    for routine in routines:
        flags = [f"-DSRC32_HAVE_{other}" for other in routines if other != routine]
        sources.append((f"rt{routine}", rt, SOFTFLOAT_FLAGS + flags))
    for source in (*sorted((SOFTFLOAT / "source").glob("*.c")),
                   *sorted((SOFTFLOAT / "source" / "8086").glob("*.c"))):
        sources.append((source.stem, source, SOFTFLOAT_FLAGS))
    return sources


def build_library(compiler: Path, out_dir: Path) -> list[Path]:
    """Compiles the runtime units that are older than their source or the compiler."""
    out_dir.mkdir(parents=True, exist_ok=True)
    outputs = []
    for index, (name, source, flags) in enumerate(runtime_sources()):
        output = out_dir / f"{name}.a"
        newest = max(source.stat().st_mtime, compiler.stat().st_mtime,
                     *(h.stat().st_mtime for h in (HERE / "include").glob("*.h")))
        if not output.exists() or output.stat().st_mtime < newest:
            compile_unit(compiler, source, f"R{index}", output, flags)
        outputs.append(output)
    return outputs


def link(units: list[str], library: list[str]) -> list[str]:
    """`units` plus the library units that define what they miss, in a fixed order."""
    providers = {}
    for index, text in enumerate(library):
        for name in DEFINITION.findall(text):
            providers.setdefault(name, index)
    defined, pending, chosen = set(), list(units), set()
    for text in units:
        defined.update(DEFINITION.findall(text))
    while pending:
        for name in REFERENCE.findall(pending.pop()):
            index = providers.get(name)
            if name in defined or index is None or index in chosen:
                continue
            chosen.add(index)
            defined.update(DEFINITION.findall(library[index]))
            pending.append(library[index])
    return units + [library[index] for index in sorted(chosen)]


def build(sources, work: Path, *, flags=(), stack_top=DEFAULT_STACK_TOP) -> str:
    """Compiles `sources` and links the runtime into one assembly text."""
    compiler = build_compiler()
    work.mkdir(parents=True, exist_ok=True)
    units = []
    for index, source in enumerate(map(Path, sources)):
        unit = unit_name(index, source)
        units.append(compile_unit(compiler, source, unit, work / f"{unit}.a", list(flags)))
    library = [path.read_text(encoding="utf-8") for path in build_library(compiler, compiler.parent / "lib")]
    return "".join([startup(stack_top), *link(units, library)])


def assemble(text: str) -> bytes:
    return Assembler().assemble(text)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Compile C for bare-metal SRC32 with chibicc")
    parser.add_argument("sources", nargs="+", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True, help="raw image, or .a/.s with -S")
    parser.add_argument("-S", action="store_true", help="stop after writing the assembly")
    parser.add_argument("--fpu", action=argparse.BooleanOptionalAction, default=True,
                        help="use Extension F instructions for float (--no-fpu: SoftFloat)")
    parser.add_argument("-I", action="append", default=[], help="include directory")
    parser.add_argument("-D", action="append", default=[], help="macro definition")
    parser.add_argument("--stack-top", type=lambda v: int(v, 0), default=DEFAULT_STACK_TOP)
    args = parser.parse_args(argv)
    flags = [x for d in args.I for x in ("-I", d)] + [f"-D{d}" for d in args.D]
    flags += [] if args.fpu else ["--no-fpu"]
    try:
        text = build(args.sources, ROOT / "target" / "chibicc" / "obj", flags=flags, stack_top=args.stack_top)
        if args.S:
            args.output.write_text(text, encoding="utf-8")
        else:
            args.output.write_bytes(assemble(text))
    except (CompileError, ValueError, OSError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
