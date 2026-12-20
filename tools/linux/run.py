#!/usr/bin/env python3
"""Boot a SRC32 Linux image on src32_testbench and print its serial output.

    python tools/linux/run.py IMAGE [--ram MIB] [--frames N] [--input FRAME=TEXT] [--cpu KIND]

IMAGE is arch/src32/boot/Image. --input types TEXT (with \\n for Enter) into
the serial console at that frame and may be repeated.
"""
import argparse
import os
import pathlib
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]


def testbench():
    if os.environ.get("SRC32_TESTBENCH"):
        return os.environ["SRC32_TESTBENCH"]
    name = "src32_testbench" + (".exe" if os.name == "nt" else "")
    return str(REPO / "target" / "release" / name)


def boot(image, ram=64, frames=1200, inputs=(), cpu="pipeline", timeout=1800, extra=()):
    """Returns (serial output, the testbench's CompletedProcess)."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        # Without `bios`, the testbench starts the image itself at address 0.
        (tmp / "config.yaml").write_text(f"memory:\n  ram_mib: {ram}\n")
        command = [testbench(), str(pathlib.Path(image).resolve()), "--cpu", cpu, "--frames", str(frames),
                   "--skip-render-checks", "--dump-uart", str(tmp / "uart.txt"), *extra]
        for n, (frame, text) in enumerate(inputs):
            path = tmp / f"input{n}"
            path.write_bytes(text.encode())
            command += ["--uart-rx", f"{frame}={path}"]
        proc = subprocess.run(command, cwd=tmp, capture_output=True, text=True, timeout=timeout)
        uart = tmp / "uart.txt"
        return (uart.read_bytes().decode("utf-8", "replace") if uart.exists() else ""), proc


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("--ram", type=int, default=64)
    parser.add_argument("--frames", type=int, default=1200)
    parser.add_argument("--input", action="append", default=[])
    parser.add_argument("--cpu", default="jit-relaxed")
    parser.add_argument("extra", nargs="*", help="more testbench options, after --")
    args = parser.parse_args()
    inputs = []
    for item in args.input:
        frame, text = item.split("=", 1)
        inputs.append((int(frame), text.replace("\\n", "\n")))
    output, proc = boot(args.image, args.ram, args.frames, inputs, args.cpu, extra=args.extra)
    sys.stdout.write(output.replace("\r", ""))
    sys.stderr.write(proc.stdout[-2000:] + proc.stderr[-2000:])
    return proc.returncode


if __name__ == "__main__":
    sys.exit(main())
