#!/usr/bin/env python3
"""Build the CPT32 browser frontend and stage it under web/www/.

Usage: python web/build.py [--debug]
Serve afterwards with: python web/serve.py
"""

import pathlib
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
WWW = HERE / "www"
TARGET = "wasm32-unknown-unknown"


def build_program() -> None:
    """Assemble the TinyBASIC guest that the page boots (.wax v2)."""
    source = ROOT / "tinybasic.sol"
    object_file = HERE / "target" / "tinybasic.a"
    image = WWW / "tinybasic.wax"
    if image.exists() and image.stat().st_mtime >= source.stat().st_mtime:
        return
    object_file.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [sys.executable, str(ROOT / "tools/solc/solc.py"), "compile", str(source), "-o", str(object_file)],
        cwd=ROOT,
        check=True,
    )
    subprocess.run(
        [sys.executable, str(ROOT / "tools/asm/asm.py"), str(object_file), "-o", str(image)],
        cwd=ROOT,
        check=True,
    )
    print(f"{source} -> {image} ({image.stat().st_size} bytes)")


def main() -> int:
    profile = "debug" if "--debug" in sys.argv[1:] else "release"
    WWW.mkdir(exist_ok=True)
    build_program()
    command = [
        "cargo",
        "build",
        "--manifest-path",
        str(HERE / "Cargo.toml"),
        "--target",
        TARGET,
        "--profile",
        profile,
    ]
    subprocess.run(command, cwd=ROOT, check=True)
    built = HERE / "target" / TARGET / profile / "cpt32_web.wasm"
    shutil.copyfile(built, WWW / "cpt32_web.wasm")
    print(f"{built} -> {WWW / 'cpt32_web.wasm'} ({built.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
