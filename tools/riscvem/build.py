#!/usr/bin/env python3
"""外部の riscv_em（GPL-3.0）を pkcl と Newlib で組み、Foundation の rvemu.wax を作る。

riscv_em はリポジトリに含めず、取得済みのソースを指定する。パッチは当てない。

    python tools/riscvem/build.py --riscv-em-source DIR --newlib-source DIR \\
        --fnd-wal root/lib/fnd.1.wal --out target/foundation-rvemu

できた rvemu.wax は riscv_em を含むので、配布する場合は GPL-3.0 に従う。
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# 上流の main.c、soc、simple_uart はホスト OS 向けなので使わない。pmp.c、clint.c（little-endian
# 前提）と uart_8250.c（不具合あり）は rvemu_foundation.c の実装に置き換える。
SOURCES = (
    "core/core.c", "core/csr/csr.c", "core/trap/trap.c", "core/mmu/mmu.c",
    "peripherals/plic/plic.c",
)
INCLUDES = ("core", "core/csr", "core/pmp", "core/trap", "core/mmu", "peripherals/clint",
            "peripherals/plic")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--riscv-em-source", type=Path, required=True)
    p.add_argument("--newlib-source", type=Path, required=True)
    p.add_argument("--fnd-wal", type=Path, required=True)
    p.add_argument("--out", type=Path, default=ROOT / "target/foundation-rvemu")
    p.add_argument("--clang")
    p.add_argument("--cache", type=Path, help="Newlib IR cache")
    p.add_argument("-O", dest="optimization", default="-O2", choices=["-O0", "-O1", "-O2", "-Os", "-Oz"])
    p.add_argument("-j", "--jobs", type=int, default=4)
    args = p.parse_args(argv)
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    source = args.riscv_em_source.resolve()
    sources = [source / "src" / name for name in SOURCES]
    missing = [s for s in sources if not s.is_file()]
    if missing:
        raise SystemExit(f"{source}: not a riscv_em source tree ({missing[0]})")
    pkcl = ROOT / "foundation/lib/pkcl"
    sources += [HERE / "rvemu_foundation.c", *sorted(pkcl.glob("*.c")), pkcl / "newlib/syscalls.c",
                *sorted((pkcl / "posix").glob("*.c"))]
    includes = [*(source / "src" / name for name in INCLUDES),
                ROOT / "foundation/include/pkcl-posix", ROOT / "foundation/include", ROOT / "sdk/cpt32/include"]
    command = [sys.executable, str(ROOT / "tools/llvm-src32/driver.py"), *map(str, sources),
               args.optimization, "-j", str(args.jobs)]
    for include in includes:
        command += ["-I", str(include)]
    command += ["-D", "PKCL_LIBC",
                "--newlib-source", str(args.newlib_source.resolve()), "--newlib-profile", "posix",
                "--newlib-cache", str((args.cache or args.out / "newlib-cache").resolve()),
                "--entry", "pkcl_start", "--wax4", "--image-id", "rvemu",
                "--user-stack-size", "0x10000", "--heap-hint", "0x20000",
                "--import-wal", str(args.fnd_wal.resolve()), "-o", str(args.out / "rvemu.wax")]
    if args.clang:
        command += ["--clang", args.clang]
    result = subprocess.run(command)
    if result.returncode:
        raise SystemExit(result.returncode)
    (args.out / "sources.json").write_text(json.dumps({
        "riscv_em": str(source), "newlib": str(args.newlib_source.resolve()),
    }, indent=2) + "\n", encoding="utf-8")
    print(f"rvemu: {args.out / 'rvemu.wax'}")


if __name__ == "__main__":
    main()
