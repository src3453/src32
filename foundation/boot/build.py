"""Builds the Foundation boot images into OUT.

    python foundation/boot/build.py OUT [--clang PATH] [-O0|-O1|-O2] [--stop-ticks N]
                                        [--root DIR] [--bin-dir DIR ...] [--disk-blocks N]
                                        [--game DIR]

--game DIR builds a single game image instead: a minimal kernel (without the
UART/SLINK, CNET, VPU and PeC stream drivers), the console, disk, fs and init
services, /bin/advge.wax and /bin/sgubplay.wax, /lib/fnd.1.wal and
/lib/advge.1.wal, and DIR as /game. init starts `advge /game` in place of the
shell (doc/spec_Foundation_advge.md §13).

The programs (doc/spec_Foundation.md §5.2). Every one is a WAX v4 (driver
--wax4, doc/spec_WAX_v4.md), which is position independent: the kernel loads it
into any free RAM, so none of them has an address of its own:

    init       starts /bin/shell.wax (services/init)
    console    the console service (services/console)
    disk       the disk service, blk_io for fs (services/disk)
    fs         the fs service (fs/)
    pipe       the pipe service (services/pipe)
    pty        the pseudo-terminal service (services/pty)
    shell      /bin/shell.wax (doc/spec_Foundation_shell.md)
    /bin/*     the standard commands (bin/, §10.3 of the shell spec)

libfnd is the WAL "fnd" 1.5 (/lib/fnd.1.wal, exports in lib/fnd/fnd.exports),
and the shell and the commands are WAX v4 that import it; fnd_proc_exec
reads it from /lib when it starts them (§9.5). init and the services are
FNDBOOT modules (§11) with libfnd linked in, since the kernel starts them
before there is an fs.

The four modules (init, console, disk, fs) go into FNDBOOT (§11); /bin and /lib are
files on the boot disk, which fs serves as "/".

Environment: FND_MM=nommu builds the kernel for physical memory only, which
is what a CPU without Extension V runs; otherwise it uses virtual memory when
CPUID reports V (doc/foundation_vm_plan.md).

Outputs:
  root/           /bin/*.wax (the shell and the commands), /lib/fnd.1.wal, /lib/lzma.1.wal, /lib/rle.1.wal, /lib/code.1.wal, /lib/crypt.1.wal, /lib/sgc.1.wal, /lib/gui.1.wal, /lib/cnet.1.wal, /lib/l3p.1.wal, /lib/pika.1.wal, /lib/stb.1.wal, /lib/obj.1.wal, /lib/tcon.1.wal, /lib/html.1.wal, /lib/advge.1.wal and /lib/gl.1.wal
                  (with the advge sample game in /usr/share/advge/demo)
  foundation.wax  kernel + module-only FNDBOOT as a block at 0x200000; the host
                  loads it directly (§11 without stage1) and fs mounts IDC slot 0 as "/"
  kernel.bin      kernel raw image for 0x00010000, entered by stage1
  fndboot.bin     FNDBOOT: kernel.bin and the module table (§11)
  stage1.bin      boot sector (foundation/boot/stage1.a)
  foundation.img  bootable FS2 volume (doc/spec_FS2.md): stage1 in block 0, FNDBOOT
                  in the reserved boot area, root/, plus the files under --root

--stop-ticks makes the kernel stop with R1 = 42 at that tick (tests).
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
import sys

HERE = Path(__file__).resolve().parent
FOUNDATION = HERE.parent
ROOT = FOUNDATION.parent
DRIVER = ROOT / "tools/llvm-src32/driver.py"
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools/fs2"))
sys.path.insert(0, str(ROOT / "tools/wax"))
import fndboot  # noqa: E402
import wide_font  # noqa: E402
import gui_font  # noqa: E402
import tang_font  # noqa: E402
import fs2  # noqa: E402
import wax  # noqa: E402

STACK = 0x4000
FS_STACK = 0x8000
FND_PRIO_SERVICE = 1
FND_PRIO_APP = 2
FND_CAP_DISK = 0x4  # include/foundation/ipc.h
FND_CAP_SVC = 0x8
KERNEL_LOAD = 0x00010000
KERNEL_STACK_TOP = 0x00100000
FNDBOOT_STAGING = 0x00200000  # where stage1 stages FNDBOOT (§11)
# Disk defaults: 8 MiB, with the reserved boot area sized for the largest
# FNDBOOT stage1 accepts (2 MiB), so a bigger kernel never needs a re-format.
DISK_BLOCKS = 16384
TOOLCHAIN_DISK_BLOCKS = 32768  # with /usr/sdk and room to compile on the system disk
BOOT_BLOCKS = fndboot.MAX_SIZE // fs2.BLOCK
DISK_INODES = 512  # /usr/sdk alone has about 200 files
MODE_EXEC = 0x003D  # owner RWX, other RX (doc/spec_FS2.md §8): /bin and /lib

COMMANDS = ["cat", "clear", "color", "cp", "diskinfo", "echo", "free", "hex", "keymap", "ls", "mkdir", "mode", "mv", "ps", "pwd", "rm", "rmdir", "sysinfo", "top",
            "tree", "uname", "tinybasic", "pika", "chip8", "uxn", "bmpview", "sgubplay", "wavplay", "cnet", "telnet", "ssh", "http", "browse", "netfs", "desktop", "calc", "about", "terminal", "files", "waxinfo", "objview", "edit", "disasm", "hexdump", "more", "less", "advge", "gldemo", "pbrdemo"]
# --game: what a single advge game needs, and the kernel files it leaves out (kernel/minimal.c stands in).
GAME_COMMANDS = ["sgubplay", "advge"]
GAME_LIBS = ["advge"]
GAME_SERVICES = ["console", "disk", "fs", "init"]
GAME_UNUSED_KERNEL = {"slink.c", "cnet.c", "cnet_soft.c", "vpu.c", "pec.c"}
# The C development tools (doc/spec_Foundation_cc.md), built by their own
# scripts: cc (lib/cc/build.py, with /usr/sdk) and asm (tools/solc-rs, which
# needs the Rust toolchain; skipped with a message without it).
TOOLCHAIN = ["cc", "asm"]

INCLUDES = ["-I", str(ROOT / "sdk/cpt32/include"), "-I", str(FOUNDATION / "include"),
            "-I", str(FOUNDATION / "lib/fnd")]
# The toolchain links every function it is given, so the static programs
# that start no others leave out proc.c.
LIBFND = [FOUNDATION / "lib/fnd" / name for name in ("start.c", "mem.c", "strerror.c")]
LIBFND_PROC = FOUNDATION / "lib/fnd/proc.c"
# Only the WAL exports these; static users (fs, whose slot is nearly full) leave them out.
LIBFND_RENAME = FOUNDATION / "lib/fnd/rename.c"
LIBFND_VOLUME = FOUNDATION / "lib/fnd/volume.c"
KERNEL = [FOUNDATION / "kernel" / name for name in ("sched.c", "proc.c", "mm.c", "trap.c", "ipc.c", "fb.c", "sgu.c", "sgc.c", "vpu.c", "pec.c", "input.c", "slink.c", "cnet.c", "cnet_soft.c", "blk.c", "wax.c",
                                                     "fndboot.c")]
LZMA_DIR = FOUNDATION / "lib/lzma"
SGC_DIR = FOUNDATION / "lib/sgc"
# Commands that import /lib/sgc.1.wal (libsgc) as well as fnd.
SGC_COMMANDS = {"chip8", "uxn"}
CNET_DIR = FOUNDATION / "lib/cnet"
# Commands that import /lib/gui.1.wal (libgui) as well as fnd: the desktop and its applications.
GUI_COMMANDS = {"desktop", "calc", "about", "terminal", "files"}
# Commands that import /lib/cnet.1.wal (libcnet) as well as fnd.
CNET_COMMANDS = {"cnet"}
L3P_DIR = FOUNDATION / "lib/l3p"
# Commands that import /lib/l3p.1.wal (libl3p) as well as fnd. They link lib/cnet/cnet.c in for the
# address helpers instead of importing cnet: fnd + cnet + l3p would exceed the 8 regions of a process.
L3P_COMMANDS = {"telnet", "ssh", "http", "browse", "netfs"}
# Commands that import /lib/pika.1.wal (libpika) as well as fnd.
PIKA_COMMANDS = {"pika"}
# Commands that import /lib/stb.1.wal (libstb) as well as fnd.
STB_COMMANDS = {"objview"}
# Commands that import /lib/obj.1.wal (libobj) as well as fnd.
OBJ_COMMANDS = {"objview"}
# Commands that import /lib/tcon.1.wal (libtcon) as well as fnd.
TCON_COMMANDS = {"edit", "hex"}
TCON_DIR = FOUNDATION / "lib/tcon"
# Commands that import /lib/advge.1.wal (libadvge, which links libgui in) as well as fnd.
ADVGE_COMMANDS = {"advge"}
ADVGE_DIR = FOUNDATION / "lib/advge"
# Commands that import /lib/gl.1.wal (libgl, OpenGL 1.1 on the VPU) as well as fnd.
GL_COMMANDS = {"gldemo", "pbrdemo"}
EDITOR_DIR = FOUNDATION / "editor"
# Optional WALs under /lib (fnd is always built). Selected with --libs.
LIBS = ["lzma", "rle", "code", "crypt", "sgc", "gui", "cnet", "l3p", "pika", "stb", "obj", "tcon", "html", "advge", "gl"]
RLE_DIR = FOUNDATION / "lib/rle"
CODE_DIR = FOUNDATION / "lib/code"
CRYPT_DIR = FOUNDATION / "lib/crypt"
GUI_DIR = FOUNDATION / "lib/gui"
FS = [FOUNDATION / "fs" / name for name in ("main.c", "fs2.c", "vfs.c", "server.c", "dsfs.c")]
# KAN-38 temporary boot mitigation. Set to 1 to restore the full §10 scan.
FS2_FULL_MOUNT_CHECK = 0
ASSEMBLER = ROOT / "tools/asm/asm.py"


def driver(sources, output, args, *extra):
    # Parallelism is across driver processes (main), so each one compiles serially.
    command = [sys.executable, str(DRIVER), *map(str, sources), *INCLUDES, args.optimization,
               "-j", "1", *extra, "-o", str(output)]
    if args.clang:
        command[2:2] = ["--clang", args.clang]
    if args.artifact_cache:
        args.artifact_cache.run(command, output)
    else:
        subprocess.run(command, check=True)
    return output


def layout(stack=STACK, heap=0):
    return ["--user-stack-size", hex(stack), *(["--heap-hint", hex(heap)] if heap else [])]


def static(sources, output, args, *extra, stack=STACK, heap=0):
    """A WAX v4 with libfnd linked in (no imports)."""
    return driver([*sources, *LIBFND], output, args, "--wax4", *layout(stack, heap), *extra)


def program(sources, output, args, image_id, fnd, *libs, heap=0, stack=STACK, extra=()):
    """A WAX v4 that imports the WAL fnd, and any other WALs in libs."""
    imports = [arg for lib in (fnd, *libs) for arg in ("--import-wal", lib)]
    return driver(sources, output, args, "--wax4", "--image-id", image_id, *imports,
                  *layout(stack, heap), *extra)


def embed(name, data):
    """Big-endian words: the same bytes in SRC32 memory, 4-byte aligned."""
    padded = data + bytes(-len(data) % 4)
    words = ",".join("0x%Xu" % int.from_bytes(padded[i:i + 4], "big") for i in range(0, len(padded), 4))
    return (f"#define img_{name}_size {len(data)}u\n"
            f"static const uint32_t img_{name}[{len(padded) // 4}] = {{{words}}};\n")


def console_grants(tang=False, uart_only=False):
    """MMIO windows in con_pcg.h: VDP, PCG text, wide font, PeC input. The kernel owns the UART."""
    if uart_only:
        return []
    if tang:
        return [(0x80000000, 0x80010000, 3), (0x10000000, 0x10003000, 3),
                (0x10012C00, 0x10012CC0, 3), (0x10020000, 0x10022000, 3)]
    text = (FOUNDATION / "services/console/con_pcg.h").read_text(encoding="utf-8")
    value = {name: int(number, 16) for name, number in re.findall(r"#define (CON_PCG_\w+) (0x[0-9A-Fa-f]+)u", text)}
    return [(value[f"CON_PCG_{window}_START"], value[f"CON_PCG_{window}_END"], 3)
            for window in ("VDP", "TEXT", "FONT", "INPUT")]


def header(path, parts):
    path.write_text("\n".join(["/* Generated by foundation/boot/build.py. */", "#include <stdint.h>",
                               *parts]), encoding="utf-8")


def disk_image(stage1, boot, files, blocks):
    """An FS2 volume: stage1 in block 0, FNDBOOT in the reserved area, files = {path: (bytes, mode)}."""
    img = fs2.format_image(blocks, BOOT_BLOCKS, DISK_INODES)
    volume = fs2.Volume(img)
    volume.install_boot(boot, stage1)
    for path, (data, mode) in sorted(files.items()):
        volume.mkdir(path.rsplit("/", 1)[0] or "/", parents=True)
        volume.put(path, data, mode=mode)
    problems = fs2.check_image(img)
    if problems:
        raise RuntimeError(f"generated image does not mount: {problems[0]}")
    return img


def overlay_files(files, additions):
    """Apply precedence using the disk's Unicode case folding, before sorting."""
    for path, payload in additions.items():
        key = fs2.fold(path)
        for old in list(files):
            if fs2.fold(old) == key:
                del files[old]
        files[path] = payload


def external_bins(directories):
    """Snapshot direct .wax children before the build can overwrite outputs."""
    files = {}
    for directory in directories:
        if not directory.is_dir():
            raise ValueError(f"--bin-dir is not a directory: {directory}")
        programs = sorted(p for p in directory.iterdir() if p.is_file() and p.suffix.lower() == ".wax")
        if not programs:
            raise ValueError(f"--bin-dir contains no .wax files: {directory}")
        overlay_files(files, {"/bin/" + program.name: (program.read_bytes(), MODE_EXEC) for program in programs})
    return files


def parse_selection(parser, option, text, available):
    """A comma-separated subset of available, in the canonical order; None selects everything."""
    if text is None:
        return list(available)
    names = [name.strip() for name in text.split(",") if name.strip()]
    unknown = sorted(set(names) - set(available))
    if unknown:
        parser.error(f"{option}: unknown {', '.join(unknown)} (available: {', '.join(available)})")
    return [name for name in available if name in names]


def load_script(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_toolchain(tools, out, fnd, args):
    """/bin/cc.wax with /usr/sdk, and /bin/asm.wax."""
    root = out / "root"
    if "cc" in tools:
        cc_build = load_script("cc_build", FOUNDATION / "lib/cc/build.py")
        cc_build.build_sdk(root / "usr/sdk")
        cc_build.build_command(root / "bin/cc.wax", Path(fnd), args.clang,
                               run=args.artifact_cache.run if args.artifact_cache else None)
    if "asm" in tools:
        sys.path.insert(0, str(ROOT / "tools/llvm-src32"))
        import cargo_src32
        problem = cargo_src32.toolchain_problem()
        if problem:
            print(f"Skipping /bin/asm.wax (cc needs it to write programs): {problem}", flush=True)
            (root / "bin/asm.wax").unlink(missing_ok=True)
            return
        solc_build = load_script("solc_rs_build", ROOT / "tools/solc-rs/build.py")
        solc_build.build_command("asm", root / "bin/asm.wax", Path(fnd).resolve(), args.clang)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("--platform", choices=("cpt32", "tang-console"), default="cpt32",
                        help="tang-console: PCG + UART, MicroSD dd0 (IDC PIO), SDRAM root dd1; no DMAC")
    parser.add_argument("--console", choices=("auto", "uart"), default="auto",
                        help="Tang Console defaults to PCG + UART; uart supports older RTL without VDP")
    parser.add_argument("--root-drive", choices=("ramdisk", "microsd"), default="ramdisk",
                        help="Tang root filesystem: UART-loaded RAM disk (default) or MicroSD dd0")
    parser.add_argument("--ramdisk", choices=("sdram0-split", "sdram1"), default="sdram0-split",
                        help="Tang Console RAM disk: split SDRAM0 16+16 MiB (default), or separate 32 MiB SDRAM1")
    parser.add_argument("--clang")
    parser.add_argument("--cache-dir", type=Path, default=os.environ.get("FND_ARTIFACT_CACHE") or None,
                        help="reuse compiler outputs from this directory (default: FND_ARTIFACT_CACHE or disabled)")
    parser.add_argument("-j", "--jobs", type=int, default=0, metavar="N",
                        help="parallel driver processes (default: CPU count; the images do not depend on N)")
    parser.add_argument("--stop-ticks", type=int)
    parser.add_argument("--root", type=Path, help="host directory copied into the disk root (e.g. root/bin/*.wax)")
    parser.add_argument("--bin-dir", type=Path, action="append", default=[], metavar="DIR",
                        help="add direct *.wax children to /bin after --root; repeatable, later directories win")
    parser.add_argument("--commands", metavar="LIST",
                        help="comma-separated /bin commands to build (default: all; empty for none). "
                             "The shell is always built. Available: " + ", ".join(COMMANDS + TOOLCHAIN))
    parser.add_argument("--libs", metavar="LIST",
                        help="comma-separated optional /lib WALs to build (default: all; empty for none). "
                             "fnd is always built. Available: " + ", ".join(LIBS))
    parser.add_argument("--disk-blocks", type=int,
                        help=f"disk size in blocks (default {DISK_BLOCKS}; {TOOLCHAIN_DISK_BLOCKS} with cc)")
    parser.add_argument("--game", type=Path, metavar="DIR",
                        help="build a minimal image that runs the advge game in DIR (with main.adv)")
    level = parser.add_mutually_exclusive_group()
    for n in range(3):
        level.add_argument(f"-O{n}", dest="optimization", action="store_const", const=f"-O{n}")
    parser.set_defaults(optimization="-O1")
    args = parser.parse_args(argv)
    fpga = args.platform == "tang-console"
    # objview's PBR view needs libgl next to libstb and libobj. That does not fit
    # the page pool of a 16 MiB machine without an MMU, and the FPGA's VPU has no
    # VSIv2, so those builds keep the /dev/vpu view only.
    objview_pbr = not fpga and os.environ.get("FND_MM") not in ("nommu", "slot")
    gl_commands = GL_COMMANDS | ({"objview"} if objview_pbr else set())
    if args.root_drive == "microsd" and not fpga:
        parser.error('--root-drive microsd requires --platform tang-console')
    if args.console == "uart" and not fpga:
        parser.error("--console uart requires --platform tang-console")
    if args.game is not None:
        if fpga:
            parser.error("--game needs the SGC; the Tang Console does not have it")
        if args.commands is not None or args.libs is not None or args.bin_dir:
            parser.error("--game chooses the programs itself: drop --commands, --libs and --bin-dir")
        if not (args.game / "main.adv").is_file():
            parser.error(f"--game: {args.game} has no main.adv")
        args.commands, args.libs = ",".join(GAME_COMMANDS), ",".join(GAME_LIBS)
    commands = parse_selection(parser, "--commands", args.commands, COMMANDS + TOOLCHAIN)
    if fpga and args.commands is None:
        # The RAM disk of the board is loaded over the UART: the C toolchain only on request.
        commands = [name for name in commands if name not in TOOLCHAIN]
    tools = [name for name in commands if name in TOOLCHAIN]
    if args.disk_blocks is None:
        args.disk_blocks = TOOLCHAIN_DISK_BLOCKS if "cc" in tools else DISK_BLOCKS
    commands = [name for name in commands if name not in TOOLCHAIN]
    libs = parse_selection(parser, "--libs", args.libs, LIBS)
    for name in commands:
        if name in SGC_COMMANDS and "sgc" not in libs:
            parser.error(f"--commands {name} imports /lib/sgc.1.wal; add sgc to --libs")
        if name in GUI_COMMANDS and "gui" not in libs:
            parser.error(f"--commands {name} imports /lib/gui.1.wal; add gui to --libs")
        if name in CNET_COMMANDS and "cnet" not in libs:
            parser.error(f"--commands {name} imports /lib/cnet.1.wal; add cnet to --libs")
        if name in L3P_COMMANDS and "l3p" not in libs:
            parser.error(f"--commands {name} imports /lib/l3p.1.wal; add l3p to --libs")
        if name in PIKA_COMMANDS and "pika" not in libs:
            parser.error(f"--commands {name} imports /lib/pika.1.wal; add pika to --libs")
        if name in STB_COMMANDS and "stb" not in libs:
            parser.error(f"--commands {name} imports /lib/stb.1.wal; add stb to --libs")
        if name in OBJ_COMMANDS and "obj" not in libs:
            parser.error(f"--commands {name} imports /lib/obj.1.wal; add obj to --libs")
        if name in TCON_COMMANDS and "tcon" not in libs:
            parser.error(f"--commands {name} imports /lib/tcon.1.wal; add tcon to --libs")
        if name in ADVGE_COMMANDS and "advge" not in libs:
            parser.error(f"--commands {name} imports /lib/advge.1.wal; add advge to --libs")
        if name in gl_commands and "gl" not in libs:
            parser.error(f"--commands {name} imports /lib/gl.1.wal; add gl to --libs")
    uart_only = fpga and args.console == "uart"
    ramdisk_bytes = 0x01000000 if args.ramdisk == "sdram0-split" else 0x02000000
    if fpga and args.disk_blocks > ramdisk_bytes // 512:
        parser.error("disk image exceeds the selected Tang Console RAM-disk capacity")
    try:
        bins = external_bins(args.bin_dir)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    args.artifact_cache = None
    if args.cache_dir:
        from artifact_cache import ArtifactCache
        if any(args.cache_dir.resolve().is_relative_to(tree.resolve())
               for tree in (args.out / "root", args.root) if tree is not None):
            parser.error("--cache-dir must be outside the trees copied into the disk image")
        try:
            args.artifact_cache = ArtifactCache(args.cache_dir, args.clang)
        except (OSError, ValueError) as error:
            parser.error(str(error))
    cached_run = args.artifact_cache.run if args.artifact_cache else None
    out = args.out
    root = out / "root"
    (root / "bin").mkdir(parents=True, exist_ok=True)
    (root / "lib").mkdir(parents=True, exist_ok=True)
    # OUT is reused between builds: drop what an earlier build left for modules that are not selected now.
    for name in set(COMMANDS) - set(commands):
        (root / "bin" / f"{name}.wax").unlink(missing_ok=True)
    for name in set(TOOLCHAIN) - set(tools):
        (root / "bin" / f"{name}.wax").unlink(missing_ok=True)
    if "cc" not in tools:
        shutil.rmtree(root / "usr/sdk", ignore_errors=True)
    for name in set(LIBS) - set(libs):
        (root / "lib" / f"{name}.1.wal").unlink(missing_ok=True)
    services = FOUNDATION / "services"

    jobs = args.jobs if args.jobs > 0 else (os.cpu_count() or 1)
    pool = ThreadPoolExecutor(max_workers=jobs)
    # Every image below is an independent driver run, except that /bin programs import the fnd WAL.
    fnd_job = pool.submit(driver, [*LIBFND, LIBFND_PROC, LIBFND_RENAME, LIBFND_VOLUME],
                          root / "lib/fnd.1.wal", args, "--wal4",
                          "--image-id", "fnd",
                          "--abi-version", "1.5", "--exports", FOUNDATION / "lib/fnd/fnd.exports")
    # /lib/lzma.1.wal: the LZMA SDK adapter (lib/lzma, WAL "lzma" 1.0). Self-contained: it needs
    # no libfnd and no heap, so it adds nothing to the fs heap; programs that import it pass an arena.
    lzma_spec = importlib.util.spec_from_file_location("lzma_build", LZMA_DIR / "build.py")
    lzma_build = importlib.util.module_from_spec(lzma_spec)
    lzma_spec.loader.exec_module(lzma_build)
    lzma_job = None if "lzma" not in libs else pool.submit(lzma_build.build, out / "lzma", args.clang, args.optimization, run=cached_run)
    # /lib/rle.1.wal: PackBits RLE (lib/rle, WAL "rle" 1.0), also self-contained. Both follow conde.
    rle_spec = importlib.util.spec_from_file_location("rle_build", RLE_DIR / "build.py")
    rle_build = importlib.util.module_from_spec(rle_spec)
    rle_spec.loader.exec_module(rle_build)
    rle_job = None if "rle" not in libs else pool.submit(rle_build.build, out / "rle", args.clang, args.optimization, run=cached_run)
    # /lib/code.1.wal: character code conversion (lib/code, WAL "code" 1.0), also self-contained.
    code_spec = importlib.util.spec_from_file_location("code_build", CODE_DIR / "build.py")
    code_build = importlib.util.module_from_spec(code_spec)
    code_spec.loader.exec_module(code_build)
    code_job = None if "code" not in libs else pool.submit(code_build.build, out / "code", args.clang, args.optimization, run=cached_run)
    # /lib/crypt.1.wal: ChaCha20, Poly1305, AEAD, SHA-256, HMAC/HKDF and X25519 (ABI 1.1), self-contained.
    crypt_spec = importlib.util.spec_from_file_location("crypt_build", CRYPT_DIR / "build.py")
    crypt_build = importlib.util.module_from_spec(crypt_spec)
    crypt_spec.loader.exec_module(crypt_build)
    crypt_job = None if "crypt" not in libs else pool.submit(crypt_build.build, out / "crypt", args.clang, args.optimization, run=cached_run)

    kernel_args = ["--origin", hex(KERNEL_LOAD), "--stack-top", hex(KERNEL_STACK_TOP)]
    if fpga:
        kernel_args += ["-D", "FND_PLATFORM_TANG", "-D", "FND_COPY_DMA_MIN=0",
                        "-D", f"FND_TANG_ROOT_DRIVE={0 if args.root_drive == 'microsd' else 1}u",
                        "-D", f"FND_RAMDISK_SECTORS={ramdisk_bytes // 512}u"]
    if args.stop_ticks is not None:
        kernel_args += ["-D", f"FOUNDATION_BOOT_STOP_TICKS={args.stop_ticks}u"]
    if os.environ.get("FND_MM") in ("nommu", "slot"):
        # Ignore Extension V and run on physical memory even on a CPU that has it
        # (doc/foundation_vm_plan.md); the tests use this to check both backends.
        kernel_args += ["-D", "FND_MM_NOMMU_ONLY"]
    kernel_sources = KERNEL
    if args.game is not None:
        kernel_sources = [path for path in KERNEL if path.name not in GAME_UNUSED_KERNEL]
        kernel_sources.append(FOUNDATION / "kernel/minimal.c")
    image_job = pool.submit(driver, [HERE / "main.c", *kernel_sources], out / "foundation.wax", args,
                            "-D", "FOUNDATION_BOOT_EMBEDDED", *kernel_args)
    kernel_job = pool.submit(driver, [HERE / "main.c", *kernel_sources], out / "kernel.bin", args, *kernel_args)

    # §11: spawned in this order, init last.
    console_sources = [services / "console/main.c", services / "console/con_pcg.c",
                       services / "console/con_uart.c", services / "console/con_serial.c"]
    console_options = []
    if uart_only:
        console_options = ["-D", "FND_CON_UART_ONLY"]
    elif args.game is not None:
        console_options = ["-D", "FND_CON_NARROW"]
        (root / "lib/unifont.lzb").unlink(missing_ok=True)
    elif fpga:
        console_sources.append(services / "console/con_tang.c")
        console_options = ["-D", "FND_CON_TANG", "-I",
                           str(tang_font.write_header(out / "console/con_tang_font.h").parent)]
    else:
        console_sources += [services / "console/con_wide.c", services / "console/con_wide_disk.c",
                            LZMA_DIR / "vendor/LzmaDec.c"]
        console_options = ["-I", str(wide_font.write_header(out / "console/con_wide_font.h").parent),
                           "-D", "CON_WIDE_DISK", "-D", "Z7_ST", "-I", str(LZMA_DIR / "vendor"),
                           "-I", str(LZMA_DIR / "compat")]
        wide_font.write_lzma_blocks(root / "lib/unifont.lzb")
    def service(function, sources, output, *options, **keywords):
        """Submits a service module; None for one a --game image does not start."""
        if args.game is not None and output.stem not in GAME_SERVICES:
            return None
        return pool.submit(function, sources, output, *options, **keywords)

    specs = [
        dict(name="console", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             grants=console_grants(tang=fpga, uart_only=uart_only),
             image=service(static, console_sources,
                               out / "console.wax", args, "-I", str(services / "console"),
                               *console_options)),
        dict(name="disk", priority=FND_PRIO_SERVICE, caps=FND_CAP_DISK | FND_CAP_SVC,
             image=service(static, [services / "disk/main.c", services / "disk/cache.c"],
                               out / "disk.wax", args,
                               *(["-D", "DISK_CACHE_WINDOWS=4u"] if fpga else []))),
        dict(name="fs", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             image=service(static, [*FS, FOUNDATION / "lib/fnd/name.c"], out / "fs.wax", args,
                               f"-DFS2_FULL_MOUNT_CHECK={FS2_FULL_MOUNT_CHECK}",
                               "-I", str(FOUNDATION / "fs"), stack=FS_STACK)),
        dict(name="pipe", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             image=service(static, [services / "pipe/main.c"], out / "pipe.wax", args)),
        # pty (doc/spec_Foundation_API.md §9.10): /dev/ptmx and /dev/pty0../dev/pty7.
        dict(name="pty", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             image=service(static, [services / "pty/main.c"], out / "pty.wax", args)),
        # netfs (doc/spec_NET_FP.md §11): /net over CFP. It links libl3p and libcnet in.
        dict(name="netfs", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             image=service(static, [services / "netfs/main.c", L3P_DIR / "l3p.c", CNET_DIR / "cnet.c"],
                               out / "netfs.wax", args)),
        # guisrv (doc/spec_Foundation_gui.md §5): the display server. It holds /dev/fb0 only while a window
        # exists. The window surfaces live in the SGC window pool (VRAM).
        dict(name="guisrv", priority=FND_PRIO_SERVICE, caps=FND_CAP_SVC,
             image=service(static, [services / "gui/main.c", services / "gui/font.c",
                                        FOUNDATION / "lib/stb/libm.c", FOUNDATION / "lib/stb/libc.c",
                                        FOUNDATION / "lib/stb/rect_pack.c"], out / "guisrv.wax", args,
                               "-I", str(services / "gui"),
                               "-I", str(gui_font.write_header(out / "guisrv/gui_font.h").parent),
                               # stb_truetype (guisrv's TrueType text, services/gui/font.c) is compiled in.
                               "-I", str(FOUNDATION / "lib/stb/compat"), "-I", str(FOUNDATION / "lib/stb/vendor"),
                               heap=0x600000)) if not fpga else None,
        # slinkfsd (doc/spec_SLINK.md §10): files for a SLINK host; opening dev.slinkfs needs CAP_SVC.
        # Application priority: a transfer keeps it busy, which would starve the shell at SERVICE.
        dict(name="slinkfsd", priority=FND_PRIO_APP, caps=FND_CAP_SVC,
             image=service(static, [services / "slinkfsd/main.c", FOUNDATION / "lib/fnd/name.c"],
                               out / "slinkfsd.wax", args, "-I", str(FOUNDATION / "lib/fnd"))),
        dict(name="init", priority=FND_PRIO_SERVICE, caps=0,
             image=service(static, [services / "init/main.c", LIBFND_PROC], out / "init.wax", args,
                           *(["-D", "FND_INIT_GAME"] if args.game is not None else []))),
    ]

    specs = [spec for spec in specs if spec and spec["image"]]  # the optional ones are None when not built

    fnd = fnd_job.result()
    # /lib/sgc.1.wal: libsgc (lib/sgc, WAL "sgc" 1.0), which imports the fnd WAL built above.
    sgc_spec = importlib.util.spec_from_file_location("sgc_build", SGC_DIR / "build.py")
    sgc_build = importlib.util.module_from_spec(sgc_spec)
    sgc_spec.loader.exec_module(sgc_build)
    sgc_job = pool.submit(sgc_build.build, out / "sgc", fnd, args.clang, args.optimization, run=cached_run) if "sgc" in libs else None
    # /lib/gui.1.wal: libgui (lib/gui, WAL "gui" 1.0), the immediate-mode GUI core; it imports nothing.
    gui_spec = importlib.util.spec_from_file_location("gui_build", GUI_DIR / "build.py")
    gui_build = importlib.util.module_from_spec(gui_spec)
    gui_spec.loader.exec_module(gui_build)
    gui_job = pool.submit(gui_build.build, out / "gui", args.clang, args.optimization, run=cached_run) if "gui" in libs else None
    # /lib/cnet.1.wal: libcnet (lib/cnet, WAL "cnet" 1.1), datagram sockets over /dev/cnet.
    cnet_spec = importlib.util.spec_from_file_location("cnet_build", CNET_DIR / "build.py")
    cnet_build = importlib.util.module_from_spec(cnet_spec)
    cnet_spec.loader.exec_module(cnet_build)
    cnet_job = pool.submit(cnet_build.build, out / "cnet", fnd, args.clang, args.optimization, run=cached_run) if "cnet" in libs else None
    # /lib/l3p.1.wal: libl3p (lib/l3p, WAL "l3p" 1.0), the L3P transport; it imports fnd only.
    l3p_spec = importlib.util.spec_from_file_location("l3p_build", L3P_DIR / "build.py")
    l3p_build = importlib.util.module_from_spec(l3p_spec)
    l3p_spec.loader.exec_module(l3p_build)
    l3p_job = pool.submit(l3p_build.build, out / "l3p", fnd, args.clang, args.optimization,
                          run=cached_run) if "l3p" in libs else None
    # /lib/pika.1.wal: PikaPython (lib/pika, WAL "pika" 1.0), which imports fnd.
    pika_spec = importlib.util.spec_from_file_location("pika_build", FOUNDATION / "lib/pika/build.py")
    pika_build = importlib.util.module_from_spec(pika_spec)
    pika_spec.loader.exec_module(pika_build)
    pika_job = pool.submit(pika_build.build, out / "pika", fnd, args.clang, args.optimization,
                           run=cached_run) if "pika" in libs else None
    # /lib/stb.1.wal: the stb libraries (lib/stb, WAL "stb" 1.0), which imports fnd.
    stb_spec = importlib.util.spec_from_file_location("stb_build", FOUNDATION / "lib/stb/build.py")
    stb_build = importlib.util.module_from_spec(stb_spec)
    stb_spec.loader.exec_module(stb_build)
    stb_job = pool.submit(stb_build.build, out / "stb", fnd, args.clang, args.optimization,
                          run=cached_run) if "stb" in libs else None
    # /lib/obj.1.wal: libobj, the OBJ/MTL loader (lib/obj, WAL "obj" 1.0), which imports fnd.
    obj_spec = importlib.util.spec_from_file_location("obj_build", FOUNDATION / "lib/obj/build.py")
    obj_build = importlib.util.module_from_spec(obj_spec)
    obj_spec.loader.exec_module(obj_build)
    obj_job = pool.submit(obj_build.build, out / "obj", fnd, args.clang, args.optimization,
                          run=cached_run) if "obj" in libs else None
    # /lib/tcon.1.wal: libtcon (lib/tcon, WAL "tcon" 1.0), the curses-like screen; imports fnd.
    tcon_spec = importlib.util.spec_from_file_location("tcon_build", TCON_DIR / "build.py")
    tcon_build = importlib.util.module_from_spec(tcon_spec)
    tcon_spec.loader.exec_module(tcon_build)
    tcon_job = pool.submit(tcon_build.build, out / "tcon", fnd, args.clang, args.optimization,
                           run=cached_run) if "tcon" in libs else None
    # /lib/html.1.wal: libhtml (lib/html, WAL "html" 1.0), the HTML parser and layout engine; it imports nothing.
    html_spec = importlib.util.spec_from_file_location("html_build", FOUNDATION / "lib/html/build.py")
    html_build = importlib.util.module_from_spec(html_spec)
    html_spec.loader.exec_module(html_build)
    html_job = pool.submit(html_build.build, out / "html", args.clang, args.optimization, run=cached_run) if "html" in libs else None
    # /lib/advge.1.wal: libadvge (lib/advge, WAL "advge" 1.0), the novel game engine; imports fnd, links libgui in.
    advge_spec = importlib.util.spec_from_file_location("advge_build", ADVGE_DIR / "build.py")
    advge_build = importlib.util.module_from_spec(advge_spec)
    advge_spec.loader.exec_module(advge_build)
    advge_job = pool.submit(advge_build.build, out / "advge", fnd, args.clang, args.optimization,
                            run=cached_run) if "advge" in libs else None
    # /lib/gl.1.wal: libgl (lib/gl, WAL "gl" 1.0), OpenGL 1.1 on the VPU v2; imports fnd.
    gl_spec = importlib.util.spec_from_file_location("gl_build", FOUNDATION / "lib/gl/build.py")
    gl_build = importlib.util.module_from_spec(gl_spec)
    gl_spec.loader.exec_module(gl_build)
    gl_job = pool.submit(gl_build.build, out / "gl", fnd, args.clang, args.optimization,
                         run=cached_run) if "gl" in libs else None
    program_jobs = [] if args.game is not None else [
        pool.submit(program, [FOUNDATION / "shell/shell.c"], root / "bin/shell.wax", args, "foundation.shell", fnd)]
    # The commands that import libsgc go last, so the others start while it builds.
    for name in sorted(commands, key=lambda name: name in SGC_COMMANDS or name in GUI_COMMANDS or name in CNET_COMMANDS or name in L3P_COMMANDS or name in PIKA_COMMANDS or name in STB_COMMANDS or name in ADVGE_COMMANDS or name in gl_commands):
        libs = ([sgc_job.result()] if name in SGC_COMMANDS else []) + ([gui_job.result()] if name in GUI_COMMANDS else []) + \
               ([cnet_job.result()] if name in CNET_COMMANDS else []) + ([l3p_job.result()] if name in L3P_COMMANDS else []) + \
               ([pika_job.result()] if name in PIKA_COMMANDS else []) +                ([stb_job.result()] if name in STB_COMMANDS else []) + \
               ([obj_job.result()] if name in OBJ_COMMANDS else []) +                ([tcon_job.result()] if name in TCON_COMMANDS else []) + \
               ([advge_job.result()] if name in ADVGE_COMMANDS else []) + ([gl_job.result()] if name in gl_commands else [])
        sources = [FOUNDATION / "bin" / f"{name}.c", FOUNDATION / "bin/cmd.c"]
        if name == "sgubplay":
            sources.append(ROOT / "sdk/cpt32/src/sgub.c")
        if name in L3P_COMMANDS:
            sources.append(CNET_DIR / "cnet.c")
        if name in ("http", "browse"):
            sources.append(FOUNDATION / "lib/http/http.c")
        if name == "browse": # libhtml is linked in (pure computation), not imported
            sources.append(FOUNDATION / "lib/html/html.c")
        if name == "objview" and objview_pbr:
            sources.append(FOUNDATION / "bin/objview_pbr.c")
        if name == "edit":
            sources += [EDITOR_DIR / "buffer.c", EDITOR_DIR / "syntax.c"]
        program_jobs.append(pool.submit(program, sources,
                                        root / "bin" / f"{name}.wax", args, f"foundation.{name}", fnd, *libs,
                                        stack=0x20000 if name in PIKA_COMMANDS else 0x10000 if name in STB_COMMANDS else
                                        0x8000 if name in TCON_COMMANDS or name == "browse" else
                                        0x10000 if name in ADVGE_COMMANDS else
                                        0x8000 if name in gl_commands else STACK,
                                        heap=0x80000 if name == "browse" else 0x140000 if name == "pbrdemo" else 0x100000 if name in ADVGE_COMMANDS or name in gl_commands else 0,
                                        # libstb.h needs <stdlib.h> for size_t in a program without a libc.
                                        extra=(("-I", str(FOUNDATION / "include/stb-nolibc")) if name in STB_COMMANDS else
                                        ("-I", str(EDITOR_DIR)) if name in TCON_COMMANDS else ()) +
                                        (("-D", "OBJVIEW_NO_PBR") if name == "objview" and not objview_pbr else ())))
    for name, job in (("lzma", lzma_job), ("sgc", sgc_job), ("rle", rle_job), ("code", code_job),
                      ("crypt", crypt_job), ("gui", gui_job), ("cnet", cnet_job), ("l3p", l3p_job),
                      ("pika", pika_job), ("stb", stb_job), ("obj", obj_job), ("tcon", tcon_job),
                      ("html", html_job), ("advge", advge_job), ("gl", gl_job)):
        if job is not None:
            shutil.copyfile(job.result(), root / f"lib/{name}.1.wal")
    if tools:
        program_jobs.append(pool.submit(build_toolchain, tools, out, fnd, args))
    # The advge sample game (/usr/share/advge/demo: the script and its images).
    shutil.rmtree(root / "usr/share/advge", ignore_errors=True)
    if "advge" in commands and args.game is None:
        demo_spec = importlib.util.spec_from_file_location("advge_demo", ADVGE_DIR / "demo/make_demo.py")
        demo = importlib.util.module_from_spec(demo_spec)
        demo_spec.loader.exec_module(demo)
        demo.build(root / "usr/share/advge/demo")
    for job in program_jobs:
        job.result()
    modules = [dict(spec, image=spec["image"].result().read_bytes()) for spec in specs]
    pool.shutdown()

    image = image_job.result()
    # The module-only FNDBOOT goes where stage1 stages it (§11).
    parsed = wax.parse(image.read_bytes())
    blocks = [(b["load_address"], b["data"]) for b in parsed["blocks"]]
    blocks.append((FNDBOOT_STAGING, fndboot.pack(b"", modules)))
    image.write_bytes(wax.pack(parsed["base"], parsed["entry_offset"], blocks))
    print(f"Wrote {image}")

    kernel = kernel_job.result().read_bytes()
    boot = fndboot.pack(kernel, modules)
    (out / "fndboot.bin").write_bytes(boot)
    stage1 = out / "stage1.bin"
    subprocess.run([sys.executable, str(ASSEMBLER), "-o", str(stage1), str(HERE / ("stage1_tang.a" if fpga else "stage1.a"))], check=True)
    files = {}
    def add(path, host):
        files[path] = (host.read_bytes(), MODE_EXEC if path.startswith(("/bin/", "/lib/")) or path.endswith(".wax") else None)

    trees = [root, args.root]
    if args.game is not None:
        # Only what this build made: OUT/root may hold the programs of an earlier full build.
        for name in ("bin/advge.wax", "bin/sgubplay.wax", "lib/fnd.1.wal", "lib/advge.1.wal"):
            add("/" + name, root / name)
        for host in sorted(p for p in args.game.rglob("*") if p.is_file() and p.suffix != ".sav"):
            add("/game/" + host.relative_to(args.game).as_posix(), host)
        trees = [args.root]
    for tree in trees:
        for host in sorted(p for p in tree.rglob("*") if p.is_file()) if tree else ():
            add("/" + host.relative_to(tree).as_posix(), host)
    overlay_files(files, bins)
    disk = out / "foundation.img"
    temporary = disk.with_name(disk.name + ".tmp")
    temporary.write_bytes(disk_image(stage1.read_bytes(), boot, files, args.disk_blocks))
    os.replace(temporary, disk)
    print(f"Wrote {disk}")
    if fpga:
        import json
        manifest = dict(platform="tang-console", console="uart" if uart_only else "pcg",
                        root_drive=0 if args.root_drive == 'microsd' else 1,
                        entry=KERNEL_LOAD, ramdisk=args.ramdisk,
                        ramdisk_bytes=ramdisk_bytes,
                        segments=[dict(file="kernel.bin", address=KERNEL_LOAD),
                                  dict(file="fndboot.bin", address=FNDBOOT_STAGING),
                                  dict(file="foundation.img", address=0x20000000)])
        (out / "fpga-boot.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
