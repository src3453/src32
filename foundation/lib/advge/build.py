"""Build libadvge (the advge engine and script core) as the Foundation WAL "advge" 1.0 (/lib/advge.1.wal).

It imports fnd and links libgui (lib/gui/gui.c) in: a program importing fnd, gui and advge would exceed
the 8 regions of a process (see L3P_COMMANDS in foundation/boot/build.py)."""
import argparse
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def build(out, fnd, clang=None, optimization="-O2", *, run=None):
    """fnd is the built fnd WAL (lib/fnd.1.wal) that libadvge imports."""
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    output = out / "libadvge.wal"
    command = [sys.executable, str(ROOT / "tools/llvm-src32/driver.py"),
               str(HERE / "engine.c"), str(HERE / "script.c"), str(ROOT / "foundation/lib/gui/gui.c"),
               "-I", str(ROOT / "foundation/include"), "-I", str(ROOT / "sdk/cpt32/include"),
               optimization, "--wal4", "--image-id", "advge", "--abi-version", "1.0",
               "--exports", str(HERE / "advge.exports"), "--import-wal", str(fnd), "-o", str(output)]
    if clang:
        command += ["--clang", clang]
    if run is None:
        subprocess.run(command, check=True)
    else:
        run(command, output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("--fnd", type=Path, required=True, help="the built fnd.1.wal")
    parser.add_argument("--clang")
    parser.add_argument("--optimization", choices=("-O0", "-O1", "-O2"), default="-O2")
    args = parser.parse_args()
    print(build(args.out, args.fnd, args.clang, args.optimization))


if __name__ == "__main__":
    main()
