#!/usr/bin/env python3
"""Build a bootable IDC disk image for Linux (tools/linux/boot/README.md).

    python tools/linux/boot/mkdisk.py IMAGE [--root ROOT.EXT4 [--swap-mib N]] -o linux.img

LBA 0 is the boot sector (boot.a, assembled here), LBA 1 the header and the
Image follows from LBA 2. With --root the disk gets an MBR partition table and
the file system (mkroot.py) as partition 1 at 16 MiB; the kernel mounts it as
/dev/idc0p1 and reads it on demand. --swap-mib adds a formatted Linux swap
partition (/dev/idc0p2) after it. --pad-mib grows the file.
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile
import uuid

HERE = pathlib.Path(__file__).resolve().parent
ASM = HERE.parents[1] / "asm" / "asm.py"
MAX_IMAGE = 0x00F00000  # the loader lives at 0x00F00000
PARTITION_TABLE = 446
# Fixed, after the largest Image the loader takes: the kernel can be replaced
# without moving the file system.
ROOT_LBA = 32768
ALIGN = 2048  # sectors (1 MiB), for the partition after the root
PAGE_SIZE = 4096


def boot_sector():
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / "boot.bin"
        subprocess.run([sys.executable, str(ASM), "-o", str(out), str(HERE / "boot.a")], check=True,
                       capture_output=True)
        data = out.read_bytes()
    assert len(data) == 512 and data[510:] == b"\x55\xaa"
    return data


def partition_table(partitions):
    """Four MBR entries from (start, sectors, type), LBA addressed; the first is bootable."""
    table = b""
    for n, (start, sectors, kind) in enumerate(partitions):
        table += struct.pack("<B3sB3sII", 0 if n else 0x80, b"\xfe\xff\xff", kind, b"\xfe\xff\xff",
                             start, sectors)
    return table.ljust(64, b"\0")  # the MBR format is little-endian


def swap_area(size):
    """An empty swap partition of SIZE bytes, as mkswap formats it in the guest.
    The header is in the byte order of the kernel that uses it: big-endian."""
    pages = size // PAGE_SIZE
    area = bytearray(pages * PAGE_SIZE)
    struct.pack_into(">3I", area, 1024, 1, pages - 1, 0)  # version, last page, bad pages
    area[1036:1052] = uuid.uuid4().bytes
    area[1052:1068] = b"cpt32swap".ljust(16, b"\0")  # label
    area[PAGE_SIZE - 10:PAGE_SIZE] = b"SWAPSPACE2"
    return bytes(area)


def build(image_bytes, pad_mib=0, root_bytes=None, swap_mib=0):
    if not 0 < len(image_bytes) <= MAX_IMAGE:
        raise ValueError(f"the Image is {len(image_bytes)} bytes; the loader takes 1..{MAX_IMAGE}")
    header = struct.pack(">6I", 0x4C4E5842, 1, len(image_bytes), 2, 0, 0).ljust(512, b"\0")
    body = image_bytes + bytes(-len(image_bytes) % 512)
    sector = boot_sector()
    disk = sector + header + body
    if swap_mib and root_bytes is None:
        raise ValueError("a swap partition needs a root partition")
    if root_bytes is not None:
        if any(sector[PARTITION_TABLE:510]):
            raise ValueError("boot.a overlaps the partition table")
        root = root_bytes + bytes(-len(root_bytes) % 512)
        partitions = [(ROOT_LBA, len(root) // 512, 0x83)]
        swap = b""
        if swap_mib:
            swap = swap_area(swap_mib << 20)
            swap_lba = (ROOT_LBA + len(root) // 512 + ALIGN - 1) // ALIGN * ALIGN
            partitions.append((swap_lba, len(swap) // 512, 0x82))
        disk = sector[:PARTITION_TABLE] + partition_table(partitions) + disk[510:]
        disk = disk.ljust(ROOT_LBA * 512, b"\0") + root
        if swap:
            disk = disk.ljust(swap_lba * 512, b"\0") + swap
    return disk.ljust(pad_mib << 20, b"\0")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("--pad-mib", type=int, default=0)
    parser.add_argument("--root", help="an ext4 image for partition 1")
    parser.add_argument("--swap-mib", type=int, default=0, help="add a swap partition (needs --root)")
    args = parser.parse_args()
    if args.swap_mib < 0 or (args.swap_mib and not args.root):
        parser.error("--swap-mib needs --root and a size of 0 or more")
    root = pathlib.Path(args.root).read_bytes() if args.root else None
    disk = build(pathlib.Path(args.image).read_bytes(), args.pad_mib, root, args.swap_mib)
    pathlib.Path(args.output).write_bytes(disk)
    print(f"{args.output}: {len(disk)} bytes")


if __name__ == "__main__":
    main()
