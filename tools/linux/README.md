# Linux on SRC32 / CPT32

Linux 6.18 with `arch/src32` (MMU, big-endian, UP). The kernel tree is not in this repository: it is a Linux clone with the `src32` branch (`arch/src32`, `drivers/irqchip/irq-cpt32.c`, `drivers/clocksource/timer-cpt32.c`, `drivers/tty/serial/cpt32_uart.c`).

- Needs an LLVM with the SRC32 target (branch `src32` of llvm-project) built on Linux/WSL, plus a `bin/clang.cfg` containing `--target=src32` (Kconfig probes clang without a target).
- `build.sh` builds `init/` (a freestanding self test and shell) as the initramfs and the kernel `Image`.
- `run.py IMAGE [--ram MIB] [--cpu scalar|cached|pipeline] [--input FRAME=TEXT]` boots it on `src32_testbench`; the serial output is printed.
- `run.py IMAGE -i` talks to the shell over the PeC UART from your terminal (the testbench serves the UART with `--uart-tcp`, running at real time; Ctrl-] quits).
- `test_boot.py` runs the self test (set `SRC32_LINUX_IMAGE`; skipped otherwise).

Layout: RAM at physical 0 mapped at 0xC0000000, user space below 0x80000000, ABI per `doc/spec_ABI.md` §12 (`SYSCALL 0`, number in R8; 64-bit time only, so `wait4` does not exist and `waitid` is used). Devices: UART 0x80040000 and the quad timer (IRQ3 and IRQ4), IRQC at 0xFFFF0040.

Terminal on the PCG and the PeC keyboard: `drivers/video/console/cpt32con.c` (a VT console on PCG SCREEN_MODE 1, 80x30, built-in 8x8 font, the RGB222 CLUT as it is; `display@80000000` in the DTS) and `drivers/input/keyboard/cpt32_keys.c` (the PeC event FIFO, USB HID usage to key code; `input@80040030`). The UART no longer discards the FIFO's events when `KEYBOARD_CPT32` is built in. The self-test init answers on both the serial console and `/dev/tty0` (the PCG; keys go to tty1). The kernel log is on both; `/dev/console` stays the UART.

Status: boots to the shell and passes the self test on the scalar, cached and pipeline CPUs. Not yet tried: the JIT, other RAM sizes, modules, a disk.
