"""Build the stb libraries (vendor/, public domain / MIT) as the Foundation WAL "stb" 1.0.

    python foundation/lib/stb/build.py OUT --fnd root/lib/fnd.1.wal

The WAL imports fnd for the heap. gen_resize.py first copies
stb_image_resize2.h: a WAL's static data cannot hold its function tables."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SOURCES = ["libm.c", "libc.c", "extra.c", "wrappers.c", "image.c", "image_write.c", "rect_pack.c", "truetype.c",
           "resize.c", "sprintf.c", "perlin.c", "dxt.c", "vorbis.c"]


def build(out: Path, fnd: Path, clang: str | None = None, optimization: str = "-O2", *, run=None) -> Path:
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    generated = out / "generated"
    subprocess.run([sys.executable, str(HERE / "gen_resize.py"), str(generated)], check=True,
                   stdout=subprocess.DEVNULL)
    command = [sys.executable, str(ROOT / "tools/llvm-src32/driver.py"),
               *(str(HERE / name) for name in SOURCES),
               "-I", str(generated), "-I", str(HERE / "compat"), "-I", str(HERE / "vendor"),
               "-I", str(ROOT / "foundation/include"), optimization,
               "--wal", "--page-align", "--image-id", "stb", "--abi-version", "1.0",
               "--exports", str(HERE / "stb.exports"),
               "--import-wal", str(Path(fnd).resolve()),
               "-o", str(out / "libstb.wal")]
    if clang:
        command += ["--clang", clang]
    image = out / "libstb.wal"
    if run is None:
        subprocess.run(command, check=True)
    else:
        run(command, image)
    return image


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("--fnd", type=Path, required=True, help="the built fnd.1.wal")
    parser.add_argument("--clang")
    parser.add_argument("--optimization", choices=("-O0", "-O1", "-O2"), default="-O2")
    args = parser.parse_args(argv)
    print(build(args.out, args.fnd, args.clang, args.optimization))


if __name__ == "__main__":
    main()
