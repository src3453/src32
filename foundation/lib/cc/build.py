#!/usr/bin/env python3
"""Builds the C toolchain of Foundation (doc/spec_Foundation_cc.md).

    python foundation/lib/cc/build.py OUT --wal target/foundation-boot/root/lib/fnd.1.wal [--clang PATH]

OUT/root/usr/sdk is the self-host SDK, which /bin/cc also builds with: the
headers (include), the library units (lib: libfnd, the libc, the 64-bit and
floating point helpers, compiled by the same compiler built for the host and
assembled into objects, so that the guest does not assemble them again, with
the index the linker reads), the examples and a README.
OUT/bin/cc.wax is the compiler built for Foundation with llvm-src32.
"""
import argparse
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
FOUNDATION = HERE.parents[1]
ROOT = FOUNDATION.parent
CHIBICC = ROOT / "tools" / "chibicc"
DRIVER = ROOT / "tools" / "llvm-src32" / "driver.py"
sys.path.insert(0, str(CHIBICC))
import cc  # noqa: E402
from asm import Assembler  # noqa: E402  (cc puts tools/asm on the path)

LIBFND = [FOUNDATION / "lib/fnd" / name
          for name in ("start.c", "mem.c", "strerror.c", "proc.c", "rename.c", "name.c", "name_api.c")]
LIBC = sorted((HERE / "libc").glob("*.c"))
FOUNDATION_HEADERS = ("abi.h", "api.h", "errors.h", "fnd.h", "ipc.h", "sys.h")
HEAP_BYTES = 0x400000
STACK_BYTES = 0x40000  # the parser and the code generator recurse


def install_headers(include: Path) -> None:
    """include/: the compiler's headers, the libc's and libfnd's."""
    shutil.rmtree(include, ignore_errors=True)
    shutil.copytree(CHIBICC / "include", include)
    shutil.copytree(HERE / "include", include, dirs_exist_ok=True)
    shutil.copytree(HERE / "guest", include, dirs_exist_ok=True)
    (include / "foundation").mkdir()
    for name in FOUNDATION_HEADERS:
        shutil.copyfile(FOUNDATION / "include/foundation" / name, include / "foundation" / name)


def build_sdk(sdk: Path, jobs: int = 8) -> None:
    """/usr/sdk: README.md, examples/, include/ and lib/ (crt0.o, the units and the index)."""
    compiler = cc.build_compiler()
    shutil.rmtree(sdk, ignore_errors=True)
    shutil.copytree(HERE / "sdk", sdk)
    # What /bin/cc and the programs it links are made of.
    notices = [("CPT32 (the C library and libfnd)", ROOT / "LICENSE"),
               ("chibicc (the compiler /bin/cc)", CHIBICC / "LICENSE"),
               ("Berkeley SoftFloat (floating point of linked programs)",
                ROOT / "tools/llvm-src32/runtime/softfloat/COPYING.txt")]
    text = "\n".join(f"==== {title} ====\n\n{path.read_text(encoding='utf-8')}" for title, path in notices)
    (sdk / "LICENSES.txt").write_text(text, encoding="utf-8", newline="\n")
    include = sdk / "include"
    install_headers(include)
    directory = sdk / "lib"
    directory.mkdir()
    flags = ["-I", str(include), "-I", str(FOUNDATION / "lib/fnd")]
    sources = [(source.stem if source.parent.name == "libc" else f"fnd_{source.stem}", source, flags)
               for source in (*LIBFND, *LIBC)]
    sources += cc.runtime_sources()

    def build(item):
        index, (name, source, extra) = item
        cc.compile_unit(compiler, source, f"R{index}", directory / f"{name}.a", extra)

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        list(pool.map(build, enumerate(sources)))
    for name in ("crt0.a", "syscall.a"):
        shutil.copyfile(HERE / name, directory / name)
    lines = []
    for name in [name for name, _, _ in sources] + ["syscall", "crt0"]:
        symbols = assemble_object(directory / f"{name}.a")
        if name != "crt0":  # the linker always takes it
            lines.append(" ".join([f"{name}.o", *symbols]))
    (directory / "index").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def assemble_object(source: Path) -> list[str]:
    """Replaces the unit `source` with its object; returns the symbols it defines."""
    assembler = Assembler(object_mode=True)
    assembler.assemble(source.read_text(encoding="utf-8"), source=str(source), base_dir=str(source.parent))
    source.with_suffix(".o").write_bytes(assembler.object_file())
    source.unlink()
    return sorted(name for name in assembler.symbols
                  if name.startswith("_") and not name.startswith("__solc_far_tramp_"))


def build_command(output: Path, wal: Path, clang=None) -> None:
    """/bin/cc.wax."""
    sources = [CHIBICC / name for name in cc.SOURCES] + LIBC + [HERE / "system.c"]
    command = [sys.executable, str(DRIVER), *map(str, sources), "--wax4", "--image-id", "cc",
               "--import-wal", str(wal), "--heap-hint", hex(HEAP_BYTES), "--user-stack-size", hex(STACK_BYTES),
               "-O1", "-D", "CC_FOUNDATION", "-D", "main=cc_main",
               "-I", str(HERE / "include"), "-I", str(HERE), "-I", str(FOUNDATION / "include"),
               "-I", str(ROOT / "sdk/cpt32/include"), "-o", str(output)]
    if clang:
        command += ["--clang", str(clang)]
    subprocess.run(command, check=True)


def build(out, wal, clang=None) -> None:
    out = Path(out).resolve()
    (out / "bin").mkdir(parents=True, exist_ok=True)
    build_sdk(out / "root/usr/sdk")
    build_command(out / "bin/cc.wax", Path(wal).resolve(), clang)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("--wal", type=Path, required=True, help="the built /lib/fnd.1.wal")
    parser.add_argument("--clang")
    args = parser.parse_args()
    build(args.out, args.wal, args.clang)
    command = args.out / "bin/cc.wax"
    library = sum(p.stat().st_size for p in (args.out / "root/usr/sdk").rglob("*") if p.is_file())
    print(f"{command}: {command.stat().st_size} bytes; /usr/sdk: {library} bytes")


if __name__ == "__main__":
    main()
