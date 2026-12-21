#!/usr/bin/env python3
"""Build a bootable IDC disk image for Linux (tools/linux/boot/README.md).

    python tools/linux/boot/mkdisk.py IMAGE [--root ROOT.EXT2] -o linux.img

LBA 0 is the boot sector (boot.a, assembled here), LBA 1 the header and the
Image follows from LBA 2. With --root the disk gets an MBR partition table and
the file system (mkroot.py) as partition 1 at 16 MiB; the kernel mounts it as
/dev/idc0p1 and reads it on demand. --pad-mib grows the file.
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
PARTITION_TABLE = 446
# Fixed, after the largest Image the loader takes: the kernel can be replaced
# without moving the file system.
ROOT_LBA = 32768


def boot_sector():
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / "boot.bin"
        subprocess.run([sys.executable, str(ASM), "-o", str(out), str(HERE / "boot.a")], check=True,
                       capture_output=True)
        data = out.read_bytes()
    assert len(data) == 512 and data[510:] == b"\x55\xaa"
    return data


def partition_table(start, sectors):
    """Four MBR entries: one bootable Linux partition, LBA addressed."""
    entry = struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x83, b"\xfe\xff\xff", start, sectors)
    return entry.ljust(64, b"\0")  # the MBR format is little-endian


def build(image_bytes, pad_mib=0, root_bytes=None):
    if not 0 < len(image_bytes) <= MAX_IMAGE:
        raise ValueError(f"the Image is {len(image_bytes)} bytes; the loader takes 1..{MAX_IMAGE}")
    header = struct.pack(">6I", 0x4C4E5842, 1, len(image_bytes), 2, 0, 0).ljust(512, b"\0")
    body = image_bytes + bytes(-len(image_bytes) % 512)
    sector = boot_sector()
    disk = sector + header + body
    if root_bytes is not None:
        if any(sector[PARTITION_TABLE:510]):
            raise ValueError("boot.a overlaps the partition table")
        root = root_bytes + bytes(-len(root_bytes) % 512)
        table = partition_table(ROOT_LBA, len(root) // 512)
        disk = sector[:PARTITION_TABLE] + table + disk[510:]
        disk = disk.ljust(ROOT_LBA * 512, b"\0") + root
    return disk.ljust(pad_mib << 20, b"\0")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("--pad-mib", type=int, default=0)
    parser.add_argument("--root", help="an ext2 image for partition 1")
    args = parser.parse_args()
    root = pathlib.Path(args.root).read_bytes() if args.root else None
    disk = build(pathlib.Path(args.image).read_bytes(), args.pad_mib, root)
    pathlib.Path(args.output).write_bytes(disk)
    print(f"{args.output}: {len(disk)} bytes")


if __name__ == "__main__":
    main()
