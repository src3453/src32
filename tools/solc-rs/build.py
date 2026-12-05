"""Builds /bin/solc.wax and /bin/asm.wax for Foundation and the sol libraries.

    python tools/solc-rs/build.py OUT --wal target/foundation-boot/root/lib/fnd.1.wal [--clang PATH]
    python foundation/run.py --bin-dir OUT/bin --root OUT/root

OUT/bin holds the commands; OUT/root holds /lib/sol, where solc looks up
includes that are not next to the including file. Needs the Rust toolchain of
tools/llvm-src32/cargo_src32.py.
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# Installed as /lib/sol/<name>; only libraries that work in a Foundation process.
LIBRARIES = {"foundation/fnd.sol": "sol/foundation/fnd.sol", "solstd": "sol/solstd"}
HEAP_BYTES = 0x200000
STACK_BYTES = 0x40000  # nested if/while recurse in the compiler


def build_command(name, output, wal, clang=None):
    """One of the commands, "solc" or "asm"."""
    command = [sys.executable, str(ROOT / "tools/llvm-src32/cargo_src32.py"),
               "--manifest-path", str(HERE / "fnd" / name / "Cargo.toml"),
               "--build-std", "core,alloc", "--foundation-wal", str(wal), "-O1",
               "--heap-hint", hex(HEAP_BYTES), "--user-stack-size", hex(STACK_BYTES),
               "--image-id", name, "-o", str(output)]
    if clang:
        command += ["--clang", str(clang)]
    subprocess.run(command, check=True)


def build(out, wal, clang=None):
    out = Path(out).resolve()
    (out / "bin").mkdir(parents=True, exist_ok=True)
    for name in ("solc", "asm"):
        build_command(name, out / "bin" / f"{name}.wax", wal, clang)
    library = out / "root/lib/sol"
    shutil.rmtree(library, ignore_errors=True)
    for target, source in LIBRARIES.items():
        source, target = ROOT / source, library / target
        target.parent.mkdir(parents=True, exist_ok=True)
        if source.is_dir():
            shutil.copytree(source, target)
        else:
            shutil.copyfile(source, target)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("--wal", type=Path, required=True, help="the built /lib/fnd.1.wal")
    parser.add_argument("--clang")
    args = parser.parse_args()
    build(args.out, args.wal.resolve(), args.clang)
    for path in sorted((args.out / "bin").glob("*.wax")):
        print(f"{path}: {path.stat().st_size} bytes")


if __name__ == "__main__":
    main()
