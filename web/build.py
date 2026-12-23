#!/usr/bin/env python3
"""Build the CPT32 browser frontend and stage it under web/www/.

Usage: python web/build.py [--debug] [--image foundation.img]
Serve afterwards with: python web/serve.py
"""

import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
WWW = HERE / "www"
TARGET = "wasm32-unknown-unknown"
# The JIT adds functions to the call table from JavaScript (machine.js).
RUSTFLAGS = (
    "-C target-feature=+simd128,+bulk-memory "
    "-C link-arg=--export-table -C link-arg=--growable-table"
)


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


def stage_media(image: pathlib.Path) -> None:
    """Copy what the page can boot and list it in media.json."""
    media = {"bios": None, "disks": [], "programs": [{"name": "TinyBASIC", "file": "tinybasic.wax"}]}
    if image.exists():
        shutil.copyfile(ROOT / "assets" / "bios.rom", WWW / "bios.rom")
        staged = WWW / "foundation.img"
        if not staged.exists() or staged.stat().st_mtime < image.stat().st_mtime:
            shutil.copy2(image, staged)
        media["bios"] = "bios.rom"
        media["disks"].append({"name": "Foundation", "file": staged.name, "slot": 0})
    else:
        print(f"{image} がないので TinyBASIC だけを用意します（python foundation/run.py --disk --build-only）")
    (WWW / "media.json").write_text(json.dumps(media, ensure_ascii=False), encoding="utf-8")
    shutil.copytree(ROOT / "src" / "shaders", WWW / "shaders", dirs_exist_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--debug", action="store_true", help="build with the dev profile")
    parser.add_argument("--image", type=pathlib.Path, default=ROOT / "target/foundation-boot/foundation.img",
                        help="Foundation disk image to boot")
    args = parser.parse_args()
    WWW.mkdir(exist_ok=True)
    build_program()
    stage_media(args.image)
    command = [
        "cargo",
        "build",
        "--manifest-path",
        str(HERE / "Cargo.toml"),
        "--target",
        TARGET,
        "--profile",
        "dev" if args.debug else "release",
    ]
    subprocess.run(command, cwd=ROOT, check=True, env={**os.environ, "RUSTFLAGS": RUSTFLAGS})
    built = HERE / "target" / TARGET / ("debug" if args.debug else "release") / "cpt32_web.wasm"
    shutil.copyfile(built, WWW / "cpt32_web.wasm")
    print(f"{built} -> {WWW / 'cpt32_web.wasm'} ({built.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
