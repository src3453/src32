#!/usr/bin/env python3
"""Build the ext4 root file system of the Linux disk from a gen_init_cpio list.

    python3 tools/linux/boot/mkroot.py ROOTFS_LIST -o root.ext4 [--size-mib N]

The list is the one the initramfs builds use (musl/make-rootfs.sh and friends),
so the same files go to the disk. Linux only: needs mke2fs, and fakeroot (used
automatically) unless run as root, for the owners and device nodes.
"""
import argparse
import os
import pathlib
import shutil
import stat
import subprocess
import sys
import tempfile


def parse(text):
    """[(kind, name, fields)] of a gen_init_cpio list."""
    entries = []
    for number, line in enumerate(text.splitlines(), 1):
        words = line.split()
        if not words or words[0].startswith("#"):
            continue
        kind, args = words[0], words[1:]
        least = {"dir": 4, "file": 5, "slink": 5, "nod": 7, "pipe": 4, "sock": 4}.get(kind)
        if least is None or len(args) < least:
            raise ValueError(f"line {number}: cannot use {line!r}")
        entries.append((kind, args[0], args[1:]))
    return entries


def inside(root, name):
    parts = pathlib.PurePosixPath(name).parts
    if ".." in parts:
        raise ValueError(f"{name}: '..' is not allowed")
    return root.joinpath(*[p for p in parts if p != "/"])


def populate(root, entries):
    modes = []  # applied last: a read-only directory must still take its files
    for kind, name, args in entries:
        path = inside(root, name)
        path.parent.mkdir(parents=True, exist_ok=True)
        links = []
        if kind == "dir":
            path.mkdir(exist_ok=True)
            mode, uid, gid = args[:3]
        elif kind == "file":
            source, mode, uid, gid, *links = args
            shutil.copyfile(os.path.expandvars(source), path)
        elif kind == "slink":
            target, mode, uid, gid = args[:4]
            os.symlink(target, path)
        elif kind == "nod":
            mode, uid, gid, device, major, minor = args[:6]
            kind_bit = {"c": stat.S_IFCHR, "b": stat.S_IFBLK}[device]
            os.mknod(path, kind_bit | 0o600, os.makedev(int(major), int(minor)))
        else:
            mode, uid, gid = args[:3]
            os.mknod(path, (stat.S_IFIFO if kind == "pipe" else stat.S_IFSOCK) | 0o600)
        os.lchown(path, int(uid), int(gid))
        if kind != "slink":
            modes.append((path, int(mode, 8)))
        for link in links:
            other = inside(root, link)
            other.parent.mkdir(parents=True, exist_ok=True)
            os.link(path, other)
    for path, mode in reversed(modes):
        os.chmod(path, mode)


def default_size_mib(root):
    """The files, their inodes and block tails, the journal, and room to work in."""
    used = sum((p.lstat().st_size + 4095) // 4096 * 4096 + 256 for p in root.rglob("*"))
    return (used * 5 // 4 >> 20) + 32


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("list")
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("--size-mib", type=int, help="file system size (default: the files plus free space)")
    args = parser.parse_args()
    if os.geteuid() != 0:
        os.execvp("fakeroot", ["fakeroot", sys.executable, os.path.abspath(__file__), *sys.argv[1:]])
    entries = parse(pathlib.Path(args.list).read_text())
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp) / "root"
        root.mkdir(mode=0o755)
        os.chmod(root, 0o755)
        populate(root, entries)
        size = args.size_mib or default_size_mib(root)
        pathlib.Path(args.output).unlink(missing_ok=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext4", "-b", "4096", "-L", "cpt32root", "-d", str(root),
                        args.output, f"{size}M"], check=True)
    print(f"{args.output}: {size} MiB ext4")


if __name__ == "__main__":
    main()
