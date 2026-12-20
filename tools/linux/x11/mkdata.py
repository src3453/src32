#!/usr/bin/env python3
"""Assembles the data files of the X system (fonts, XKB) from the Ubuntu packages that
fetch.sh extracted, and writes gen_init_cpio lines for them.

    mkdata.py DEBS_ROOT OUT_DIR LIST

DEBS_ROOT  the extracted xfonts-base and xkb-data (and x11-xkb-utils for the check)
OUT_DIR    where the tree is written (/usr/share/fonts/X11/misc, /usr/share/X11/xkb)
LIST       the cpio list to write (dir/file lines for every file and directory)
"""
import os
import shutil
import struct
import subprocess
import sys

FONTS = ["fixed", "5x7", "6x13", "6x13B", "6x13O", "7x13", "7x13B", "7x13O", "8x13", "8x13B", "9x15", "9x15B",
         "10x20", "cursor"]
XKB_KEEP = {
    "rules": ["evdev", "base"],
    "keycodes": ["evdev", "aliases"],
    "geometry": ["pc"],
    "symbols": ["pc", "us", "inet", "keypad", "srvr_ctrl", "level3", "level5", "shift", "ctrl", "capslock",
                "altwin", "nbsp", "group", "latin", "compose", "kpdl", "macintosh_vndr/apple", "terminate"],
}


def pcf_font_name(path):
    """The FONT property (the XLFD name) of a PCF file."""
    import gzip
    data = gzip.open(path).read() if path.endswith(".gz") else open(path, "rb").read()
    assert data[:4] == b"\x01fcp"
    ntables, = struct.unpack("<I", data[4:8])
    for i in range(ntables):
        ttype, fmt, size, off = struct.unpack("<IIII", data[8 + 16 * i:24 + 16 * i])
        if ttype != 1:        # PCF_PROPERTIES
            continue
        end = ">" if fmt & 4 else "<"
        nprops, = struct.unpack(end + "I", data[off + 4:off + 8])
        props = [struct.unpack(end + "IBi", data[off + 8 + 9 * k:off + 17 + 9 * k]) for k in range(nprops)]
        pad = (4 - (nprops * 9) % 4) % 4
        sbase = off + 8 + nprops * 9 + pad + 4
        for name_off, is_str, value in props:
            def cstr(o):
                e = data.index(b"\0", sbase + o)
                return data[sbase + o:e].decode("latin-1")
            if cstr(name_off) == "FONT" and is_str:
                return cstr(value)
    raise ValueError(path)


def main():
    debs, out, listpath = sys.argv[1:4]
    shutil.rmtree(out, ignore_errors=True)
    fdir = os.path.join(out, "usr/share/fonts/X11/misc")
    os.makedirs(fdir)
    src = os.path.join(debs, "usr/share/fonts/X11/misc")
    entries = []
    for f in sorted(os.listdir(src)):
        base = f.split(".")[0]
        if f.endswith(".pcf.gz") and (base in FONTS):
            shutil.copy(os.path.join(src, f), fdir)
            entries.append((f, pcf_font_name(os.path.join(src, f))))
    with open(os.path.join(fdir, "fonts.dir"), "w") as fh:
        fh.write(f"{len(entries)}\n")
        for f, n in entries:
            fh.write(f"{f} {n}\n")
    names = {n for _, n in entries}
    with open(os.path.join(fdir, "fonts.alias"), "w") as fh:
        for line in open(os.path.join(debs, "etc/X11/fonts/misc/xfonts-base.alias")):
            parts = line.split()
            if len(parts) == 2 and parts[1].strip('"') in names:
                fh.write(line)
    # XKB
    xsrc = os.path.join(debs, "usr/share/X11/xkb")
    xdst = os.path.join(out, "usr/share/X11/xkb")
    for d in ("types", "compat"):
        shutil.copytree(os.path.join(xsrc, d), os.path.join(xdst, d))
    for d, files in XKB_KEEP.items():
        for f in files:
            s = os.path.join(xsrc, d, f)
            if os.path.exists(s):
                os.makedirs(os.path.dirname(os.path.join(xdst, d, f)), exist_ok=True)
                shutil.copy(s, os.path.join(xdst, d, f))
    # the check: the host's xkbcomp compiles the keymap the server asks for, from this subset
    xkbcomp = os.path.join(debs, "usr/bin/xkbcomp")
    keymap = ('xkb_keymap { xkb_keycodes { include "evdev+aliases(qwerty)" }; xkb_types { include "complete" };'
              ' xkb_compat { include "complete" }; xkb_symbols { include "pc+us+inet(evdev)" };'
              ' xkb_geometry { include "pc(pc105)" }; };')
    env = dict(os.environ, LD_LIBRARY_PATH=os.path.join(debs, "usr/lib/x86_64-linux-gnu"))
    r = subprocess.run([xkbcomp, "-w", "1", "-R" + xdst, "-xkm", "-", "-o", os.path.join(out, "check.xkm")],
                       input=keymap.encode(), capture_output=True, env=env)
    sys.stderr.write(r.stderr.decode()[-2000:])
    if os.path.exists(os.path.join(out, "check.xkm")):
        os.remove(os.path.join(out, "check.xkm"))
    with open(listpath, "w") as fh:
        dirs = set()
        for root, ds, files in os.walk(out):
            rel = "/" + os.path.relpath(root, out).replace(os.sep, "/")
            if rel != "/.":
                dirs.add(rel)
        for d in sorted(dirs):
            parts = d.strip("/").split("/")
            for i in range(1, len(parts) + 1):
                p = "/" + "/".join(parts[:i])
                fh.write(f"dir {p} 755 0 0\n") if p not in globals().setdefault("_seen", set()) else None
                globals()["_seen"].add(p)
        for root, ds, files in os.walk(out):
            for f in sorted(files):
                full = os.path.join(root, f)
                fh.write(f"file /{os.path.relpath(full, out)} {full} 644 0 0\n")
    total = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(out) for f in fs)
    print(f"{len(entries)} fonts, {total // 1024} KiB in {out}")


main()
