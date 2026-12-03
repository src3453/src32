"""Build PikaPython 1.14 as the Foundation WAL "pika" 1.0 (/lib/pika.1.wal).

    python foundation/lib/pika/build.py OUT --fnd root/lib/fnd.1.wal

The upstream sources are vendored under vendor/pikapython (MIT). The official
pika compiler output in api/ is turned into a WAL-safe dynamic binding by
gen_binding.py: PikaPython's generated method tables contain code addresses,
which a WAL data block cannot hold (doc/spec_WAX_v3.md §3.1)."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
VENDOR = HERE / "vendor" / "pikapython"
CORE = VENDOR / "src"
STDLIB = VENDOR / "PikaStdLib"
API = HERE / "api"

# BaseObj.c and PikaCompiler.c carry static pointer tables and host FILE
# code. The dynamic binding does not use BaseObj's class property, and
# pika_hal.c supplies the pikafs_* stubs PikaStdData_FILEIO.c references.
CORE_EXCLUDE = {"BaseObj.c", "PikaCompiler.c", "PikaPlatform.c"}
STDLIB_EXCLUDE = {"PikaDebuger_Debuger.c", "PikaStdTask_Task.c"}


def sources() -> list[Path]:
    core = sorted(path for path in CORE.glob("*.c") if path.name not in CORE_EXCLUDE)
    stdlib = sorted(path for path in STDLIB.glob("*.c") if path.name not in STDLIB_EXCLUDE)
    return [*core, *stdlib, HERE / "pika_platform.c", HERE / "pika_hal.c", HERE / "pika_libc.c", HERE / "pika.c"]


def build(out: Path, fnd: Path, clang: str | None = None, optimization: str = "-O1", *, run=None) -> Path:
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    binding = out / "pika_binding.c"
    subprocess.run([sys.executable, str(HERE / "gen_binding.py"), str(API), str(binding)], check=True)
    command = [sys.executable, str(ROOT / "tools/llvm-src32/driver.py"),
               *map(str, sources()), str(binding),
               "-I", str(HERE), "-I", str(HERE / "compat"), "-I", str(CORE),
               "-I", str(STDLIB), "-I", str(API),
               "-I", str(ROOT / "foundation/include"), "-I", str(ROOT / "sdk/cpt32/include"),
               "-D", "PIKA_CONFIG_ENABLE", optimization,
               "--wal", "--page-align", "--image-id", "pika", "--abi-version", "1.0",
               "--exports", str(HERE / "pika.exports"),
               "--import-wal", str(Path(fnd).resolve()),
               "-o", str(out / "libpika.wal")]
    if clang:
        command += ["--clang", clang]
    image = out / "libpika.wal"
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
    parser.add_argument("--optimization", choices=("-O0", "-O1", "-O2"), default="-O1")
    args = parser.parse_args(argv)
    print(build(args.out, args.fnd, args.clang, args.optimization))


if __name__ == "__main__":
    main()
