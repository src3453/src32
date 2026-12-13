"""Build libgl (OpenGL 1.1 on the VPU, doc/spec_Foundation_gl.md) as the Foundation WAL "gl" 1.0 (/lib/gl.1.wal)."""
import argparse
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SOURCES = ("gl.c", "draw.c", "tex.c", "vsi.c", "fndgl.c", "shader.c", "glsl_parse.c", "glsl_gen.c", "glsl_link.c")


def build(out, fnd, clang=None, optimization="-O2", *, run=None):
    """fnd is the built fnd WAL (lib/fnd.1.wal) that libgl imports."""
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, str(ROOT / "tools/llvm-src32/driver.py"), *(str(HERE / f) for f in SOURCES),
               "-I", str(ROOT / "foundation/include"), "-I", str(ROOT / "sdk/cpt32/include"),
               optimization, "--wal4", "--image-id", "gl", "--abi-version", "1.0",
               "--exports", str(HERE / "gl.exports"), "--import-wal", str(fnd),
               "-o", str(out / "libgl.wal")]
    if clang:
        command += ["--clang", clang]
    output = out / "libgl.wal"
    if run is None:
        subprocess.run(command, check=True)
    else:
        run(command, output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--fnd", type=Path, required=True, help="the built fnd.1.wal")
    parser.add_argument("--clang")
    parser.add_argument("--optimization", choices=("-O0", "-O1", "-O2"), default="-O2")
    args = parser.parse_args()
    print(build(args.out, args.fnd, args.clang, args.optimization))


if __name__ == "__main__":
    main()
