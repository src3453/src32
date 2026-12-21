#!/usr/bin/env python3
"""Boot a SRC32 Linux image on src32_testbench and print its serial output.

    python tools/linux/run.py IMAGE [--ram MIB] [--frames N] [--input FRAME=TEXT] [--cpu KIND]
                            [--disk IMG ...] [--disk-out PATH] [--persist] [--bios]

IMAGE is arch/src32/boot/Image. --input types TEXT (with \\n for Enter) into
the serial console at that frame and may be repeated.
"""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]


def testbench():
    if os.environ.get("SRC32_TESTBENCH"):
        return os.environ["SRC32_TESTBENCH"]
    name = "src32_testbench" + (".exe" if os.name == "nt" else "")
    return str(REPO / "target" / "release" / name)


def write_config(tmp, ram, disks=(), bios=False, persist=False):
    """config.yaml in TMP. Each disk image is copied to TMP (slot = its index, HDD),
    so the original is never written; with PERSIST the originals are used and
    keep the guest's writes. BIOS: boot through assets/bios.rom."""
    text = f"memory:\n  ram_mib: {ram}\n"
    if bios:
        text += f"bios:\n  image: {json.dumps(str(REPO / 'assets' / 'bios.rom'))}\n"
    if disks:
        text += "disk:\n"
    for slot, path in enumerate(disks):
        if persist:
            image = json.dumps(str(pathlib.Path(path).resolve()))
        else:
            shutil.copyfile(path, tmp / f"disk{slot}.img")
            image = f'"disk{slot}.img"'
        text += f'  - slot: {slot}\n    type: "hdd"\n    image: {image}\n'
    (tmp / "config.yaml").write_text(text)


def program_path(image, tmp, bios):
    """The testbench program: IMAGE, or with BIOS a zero word (the BIOS skips the RAM boot
    and boots slot 0 of the IDC; IMAGE is then not used)."""
    if not bios:
        return str(pathlib.Path(image).resolve())
    (tmp / "zero.bin").write_bytes(bytes(4))
    return "zero.bin"


def boot(image, ram=64, frames=1200, inputs=(), cpu="pipeline", timeout=1800, extra=(), disks=(), disk_out=None,
         bios=False, persist=False):
    """Returns (serial output, the testbench's CompletedProcess). DISK_OUT: where to
    copy the first disk image after the run (to see what the guest wrote)."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        # Without `bios`, the testbench starts the image itself at address 0.
        write_config(tmp, ram, disks, bios, persist)
        command = [testbench(), program_path(image, tmp, bios), "--cpu", cpu, "--frames", str(frames),
                   "--skip-render-checks", "--dump-uart", str(tmp / "uart.txt"), *extra]
        for n, (frame, text) in enumerate(inputs):
            path = tmp / f"input{n}"
            path.write_bytes(text.encode())
            command += ["--uart-rx", f"{frame}={path}"]
        proc = subprocess.run(command, cwd=tmp, capture_output=True, text=True, timeout=timeout)
        if disk_out:
            shutil.copyfile(disks[0] if persist else tmp / "disk0.img", disk_out)
        uart = tmp / "uart.txt"
        return (uart.read_bytes().decode("utf-8", "replace") if uart.exists() else ""), proc


def interactive(image, ram=64, cpu="pipeline", extra=(), disks=(), bios=False, persist=False):
    """Boot IMAGE and bridge the guest's UART to this terminal (Ctrl-] quits).

    The testbench serves the UART on a loopback TCP port (--uart-tcp) and then
    follows the host's clock, so the shell sees real time. Keys go to the guest
    as typed bytes (Enter is CR, which the tty layer turns into NL).
    """
    import re
    import socket
    import threading

    with tempfile.TemporaryDirectory() as tmp:
        write_config(pathlib.Path(tmp), ram, disks, bios, persist)
        command = [testbench(), program_path(image, pathlib.Path(tmp), bios), "--cpu", cpu, "--frames", str((1 << 32) - 1),
                   "--skip-render-checks", "--uart-tcp", "127.0.0.1:0", *extra]
        proc = subprocess.Popen(command, cwd=tmp, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        port = None
        for line in proc.stderr:
            found = re.search(r"UART TCP listening on \S+:(\d+)", line)
            if found:
                port = int(found.group(1))
                break
        if port is None:
            proc.wait()
            sys.stderr.write("the testbench did not serve the UART\n")
            return proc.returncode or 1
        threading.Thread(target=lambda: [None for _ in proc.stderr], daemon=True).start()
        sock = socket.create_connection(("127.0.0.1", port))
        out = sys.stdout.buffer

        def pump_output():
            while True:
                data = sock.recv(4096)
                if not data:
                    break
                out.write(data)
                out.flush()
            os_exit_event.set()

        os_exit_event = threading.Event()
        threading.Thread(target=pump_output, daemon=True).start()
        sys.stderr.write("[connected; Ctrl-] quits]\n")
        try:
            if os.name == "nt":
                import msvcrt
                import time
                while not os_exit_event.is_set():
                    if not msvcrt.kbhit():
                        time.sleep(0.01)
                        continue
                    ch = msvcrt.getwch()
                    if ch in ("\x00", "\xe0"):  # arrow and function keys: skip the second code
                        msvcrt.getwch()
                        continue
                    if ch == "\x1d":
                        break
                    sock.sendall(ch.encode())
            else:
                import select
                import termios
                import tty
                fd = sys.stdin.fileno()
                saved = termios.tcgetattr(fd)
                tty.setraw(fd)
                try:
                    while not os_exit_event.is_set():
                        if not select.select([fd], [], [], 0.1)[0]:
                            continue
                        data = os.read(fd, 256)
                        if not data or b"\x1d" in data:
                            break
                        sock.sendall(data)
                finally:
                    termios.tcsetattr(fd, termios.TCSADRAIN, saved)
        finally:
            sock.close()
            proc.terminate()
            proc.wait()
    sys.stderr.write("\n")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("-i", "--interactive", action="store_true",
                        help="talk to the guest's serial console from this terminal (Ctrl-] quits)")
    parser.add_argument("--ram", type=int, default=64)
    parser.add_argument("--frames", type=int, default=1200)
    parser.add_argument("--input", action="append", default=[])
    parser.add_argument("--cpu", default="pipeline")
    parser.add_argument("--disk", action="append", default=[],
                        help="a raw disk image for the next IDC slot (a copy is used)")
    parser.add_argument("--bios", action="store_true",
                        help="boot through the BIOS from the IDC disk in slot 0 (tools/linux/boot/mkdisk.py); IMAGE is ignored")
    parser.add_argument("--persist", action="store_true",
                        help="write to the --disk files themselves, not to copies")
    parser.add_argument("--disk-out", help="copy the first disk here after the run")
    parser.add_argument("extra", nargs="*", help="more testbench options, after --")
    args = parser.parse_args()
    if args.interactive:
        return interactive(args.image, args.ram, args.cpu, args.extra, args.disk, args.bios, args.persist)
    inputs = []
    for item in args.input:
        frame, text = item.split("=", 1)
        inputs.append((int(frame), text.replace("\\n", "\n")))
    output, proc = boot(args.image, args.ram, args.frames, inputs, args.cpu, extra=args.extra,
                         disks=args.disk, disk_out=args.disk_out, bios=args.bios,
                         persist=args.persist)
    sys.stdout.write(output.replace("\r", ""))
    sys.stderr.write(proc.stdout[-2000:] + proc.stderr[-2000:])
    return proc.returncode


if __name__ == "__main__":
    sys.exit(main())
