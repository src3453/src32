#!/usr/bin/env python3
"""Build a bootable IDC disk image for Linux (tools/linux/boot/README.md).

    python tools/linux/boot/mkdisk.py IMAGE -o linux.img [--pad-mib N]

LBA 0 is the boot sector (boot.a, assembled here), LBA 1 the header and the
Image follows from LBA 2. --pad-mib grows the file so the rest can be used as
a data disk later.
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
ASM = HERE.parents[1] / "asm" / "asm.py"
MAX_IMAGE = 0x00F00000  # the loader lives at 0x00F00000


def boot_sector():
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / "boot.bin"
        subprocess.run([sys.executable, str(ASM), "-o", str(out), str(HERE / "boot.a")], check=True,
                       capture_output=True)
        data = out.read_bytes()
    assert len(data) == 512 and data[510:] == b"\x55\xaa"
    return data


def build(image_bytes, pad_mib=0):
    if not 0 < len(image_bytes) <= MAX_IMAGE:
        raise ValueError(f"the Image is {len(image_bytes)} bytes; the loader takes 1..{MAX_IMAGE}")
    header = struct.pack(">6I", 0x4C4E5842, 1, len(image_bytes), 2, 0, 0).ljust(512, b"\0")
    body = image_bytes + bytes(-len(image_bytes) % 512)
    disk = boot_sector() + header + body
    return disk.ljust(pad_mib << 20, b"\0")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("--pad-mib", type=int, default=0)
    args = parser.parse_args()
    disk = build(pathlib.Path(args.image).read_bytes(), args.pad_mib)
    pathlib.Path(args.output).write_bytes(disk)
    print(f"{args.output}: {len(disk)} bytes")


if __name__ == "__main__":
    main()
