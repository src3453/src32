# Linux on SRC32 / CPT32

Linux 6.18 with `arch/src32` (MMU, big-endian, UP). The kernel tree is not in this repository: it is a Linux clone with the `src32` branch (`arch/src32`, `drivers/irqchip/irq-cpt32.c`, `drivers/clocksource/timer-cpt32.c`, `drivers/tty/serial/cpt32_uart.c`, and the drivers below).

- Needs an LLVM with the SRC32 target (branch `src32` of llvm-project) built on Linux/WSL, plus a `bin/clang.cfg` containing `--target=src32` (Kconfig probes clang without a target).
- `build.sh` builds `init/` (a freestanding self test and shell) as the initramfs and the kernel `Image`.
- `run.py IMAGE [--disk IMG ...] [--disk-out PATH] [--ram MIB] [--cpu scalar|cached|pipeline] [--input FRAME=TEXT]` boots it on `src32_testbench`; the serial output is printed.
- `run.py IMAGE -i` talks to the shell over the PeC UART from your terminal (the testbench serves the UART with `--uart-tcp`, running at real time; Ctrl-] quits).
- `test_boot.py` runs the self test (set `SRC32_LINUX_IMAGE`; skipped otherwise).

Layout: RAM at physical 0 mapped at 0xC0000000, user space below 0x80000000, ABI per `doc/spec_ABI.md` §12 (`SYSCALL 0`, number in R8; 64-bit time only, so `wait4` does not exist and `waitid` is used). Devices: UART 0x80040000 and the quad timer (IRQ3 and IRQ4), IRQC at 0xFFFF0040.

Terminal on the PCG and the PeC keyboard: `drivers/video/console/cpt32con.c` (a VT console on PCG SCREEN_MODE 1, 80x30, built-in 8x8 font, the RGB222 CLUT as it is, Unicode mapped to the fonts' code page 437 order; `display@80000000` in the DTS) and `drivers/input/keyboard/cpt32_keys.c` (the PeC event FIFO, USB HID usage to key code; `input@80040030`). The UART no longer discards the FIFO's events when `KEYBOARD_CPT32` is built in. PeC mouse and gamepads (4 slots) are in the same driver (`input@80040030`), the PeC TRNG is `drivers/char/hw_random/cpt32-rng.c` (`/dev/hwrng`, credits the entropy pool) and the PeC RTC is `drivers/rtc/rtc-cpt32.c` (alarm on IRQ 4, `/sys/class/rtc/rtc0/wakealarm`). The self-test init answers on both the serial console and `/dev/tty0` (the PCG; keys go to tty1). The kernel log is on both; `/dev/console` stays the UART.

PCG display mode: `pcgmode [0|1|2]` (`init/pcgmode.c`, in the demo root file system) is Foundation's `mode` for Linux: 0 = 40x30 (8x8), 1 = 80x30 (8x8, the default), 2 = 80x30 with 8x16 glyphs (VDP SCREEN_MODE 0/1/3); `40`, `80` and `8x16` work too, and no argument prints the current mode. It writes the `mode` attribute of `/sys/bus/platform/devices/80000000.display/` (`cpt32con.c`), which resizes every VT (the winsize changes) and redraws; mode 2 writes the kernel's VGA 8x16 font to VRAM 0x21000 only if that area is all zero (`CPT32_CONSOLE_LOAD_FONT`, default y; with n the kernel never writes it, so `pcg.font_8x16` must supply it) (the DTS maps 0x22000 bytes of VRAM for it). The PCG screen must be seen on tty0 (the UART shell has no screen to resize).

Japanese text: in `pcgmode 2`, double width BMP characters show as 16x16 glyphs over two cells (VDP mode 3 `WIDE_KIND`). The driver copies `/lib/firmware/cpt32/unifont-bmp.chr` (`assets/unifont-bmp.chr`, in the demo root file system, 2 MiB) to VRAM 0x200000 each time the mode is selected; without the file, and in modes 0 and 1, those characters are not shown. Text written before the switch is not restored as Japanese unless the VT already kept its Unicode buffer. Single width characters outside code page 437 (half-width kana, for example) still show a fallback. For file names and line editing BusyBox is built with wide Unicode characters and no upper limit (`musl/busybox.config.sh`). musl accepts `LANG=ja_JP.UTF-8`, but dates and messages stay in English. There is no input method on the PeC keyboard.

BusyBox (musl libc): `musl/` holds the musl port (`overlay/arch/src32`, the asm in `overlay/src/*/src32`), the scripts that build musl and a static BusyBox 1.36.1 with this clang, and a root file system with BusyBox as init.

```sh
MUSL_SRC=~/musl-1.2.6 musl/build-musl.sh                  # $OUT/sysroot: libc.a, crt*.o, headers, libclang_rt.builtins.a
BUSYBOX_SRC=~/busybox-1.36.1 musl/build-busybox.sh        # ~/busybox-src32-build/busybox
musl/make-rootfs.sh                                       # + SELFTEST=musl/selftest.sh to run it at boot
ROOTFS_LIST=~/busybox-src32-build/rootfs.list ./build.sh  # kernel Image with that initramfs
python run.py -i ~/linux-src32-build/arch/src32/boot/Image
```

`test_busybox.py` boots the self-test image (`SRC32_LINUX_BB_IMAGE`). The musl port is static only (no `ldso` for src32, no `dlopen`), long double is 8 bytes, and the C library has no `fenv` or hardware-float math yet.

Disk: `drivers/block/cpt32_idc.c` drives the PeC IDC by programmed I/O (`disk-controller@80041000`), one disk `idc<slot>` per present slot; ext2 mounts and writes back cleanly. `run.py --disk IMG` puts a copy of a raw image in IDC slot 0, 1, ... (HDD); `--disk-out` copies slot 0 back after the run. DMA and the completion interrupt are not used yet.

Frame buffer: `drivers/video/fbdev/cpt32fb.c` is `/dev/fb0` (320x240 RGB555, `framebuffer@10100000`). While it is open the VDP is in graphics mode without the PCG overlay, so the bitmap is visible; the last close brings the text console back. Keep the fd open (`exec 3>/dev/fb0`) while drawing. `run.py ... -- --dump-framebuffer out.ppm` saves the final frame.

Sound: `sound/drivers/cpt32_sgu.c` is an ALSA playback card on the SGU's FIFO DAC (`sound@80020000`): S16_BE, 1 or 2 channels, 48000/n Hz for n = 1..6, no interrupt (a 4 ms timer refills the FIFOs). `init/sndtest.c` drives it with raw ioctls (`sndtest RATE CHANNELS SECONDS`); build it with `musl/src32-cc` against headers from `make headers_install` and add it to the rootfs list; `run.py ... -- --dump-audio out.raw` records the output. The wavetable, PCM RAM and modulation parts of the SGU are not used.

DMA: `drivers/dma/cpt32-dmac.c` (`dma-controller@80050000`) is a dmaengine provider for memcpy and for single-entry slave transfers to the IDC; the IDC driver uses channel 0 (`dmas` in the device tree) for requests that are one contiguous run and programmed I/O for the rest: a bounce buffer was measured and its copy costs more than the PIO it replaces (memory/2026-12-20-linux-dmac-dmaengine.md). Test memcpy with `dmatest` (`/sys/module/dmatest/parameters`).

VPU: `drivers/misc/cpt32-vpu.c` is `/dev/vpu` (`vpu@80030000`, uapi `include/uapi/linux/cpt32_vpu.h`): `write()` sends VPU command words, which the driver checks as Foundation's `/dev/vpu` does (no `SET_TARGET`, heap offsets of `SET_TEXTURE`/`DRAW_V2` are range-checked and relocated; uploads may span writes); `mmap()` maps the client heap; ioctls give info, status, idle wait, reset, resolution, double buffer, flip and the draw rectangle. Single open; a writable open switches the VDP to graphics mode (do not use it together with `/dev/fb0`) and the last close restores it. `init/vputest.c` exercises it (build with `musl/src32-cc`, run as `/bin/vputest HOLD_SECONDS`; `-- --dump-framebuffer` shows the plane). Completion is polled; no IRQ or DMA yet. SGC and libgl on Linux are not done (memory/2026-12-20-linux-vpu-sgc-design.md).

libgl: `gl/build.sh` builds `foundation/lib/gl` unchanged as a static `libgl.a` for the musl port, plus `gldemo` (a copy of `foundation/bin/gldemo.c`). `gl/shim/foundation/fnd.h` shadows libfnd's header and `gl/fnd_linux.c` emulates the `fnd_call` requests of `/dev/vpu` over `write`, `ioctl` and the mmap'ed heap, so `<foundation/vpu.h>` and libgl need no change. The console calls do nothing and `/dev/fb0` is "not found" (no VSync wait yet). Run `/bin/gldemo -t` (fixed function) or `-s` (GLSL) as the self test with `-- --dump-framebuffer X.ppm`, then `python gl/check_picture.py X.ppm [-s]`, which holds the pixel checks of `foundation/tests/gl`; both pass.

SGC: `drivers/misc/cpt32-sgc.c` is `/dev/sgc` (`sgc@80010000`, uapi `include/uapi/linux/cpt32_sgc.h`), following Foundation's `/dev/sgc`: `write()` sends 2D command words (waits for FIFO room, `EAGAIN` with `O_NONBLOCK`); ioctls reset, clear the FIFO, set the output GP, set up sprites (`SPRITE_INIT`, `SAT_WRITE`, `PATTERN_WRITE`), set resolution, double buffer and flip, switch to INDEX8 planes, point the FIFO at an offscreen target in the window pool, set the clip, write the pool and the VDP CLUT; `mmap()` maps the window pool (VRAM 0x240000-0x3FFFFF) so a program draws its INDEX8 surfaces directly and lets the FIFO do the primitives and BLIT. Single open. `cpt32-vdp.c` (`cpt32_vdp_acquire/release`) is the shared claim on the VDP graphics mode used by VPU and SGC (fb still does its own). `sgc/build.sh` builds `foundation/lib/sgc` (libsgc) unchanged as `libsgc.a` on the same `fnd/` shim as libgl, plus `sgctest`; `sgc/check_picture.py` checks its `--dump-framebuffer`.

SLINK: `drivers/tty/serial/cpt32_slink.c` (`doc/spec_SLINK.md` §15) adds the framed link to the UART driver. The line starts as the plain serial console; when `slinkd` (`tools/slink`) switches it, it carries the terminal (`ttyCPT0`), the kernel log, a raw second port (`/dev/ttySLINK0`, slinkd's AUX port), the host's keyboard, mouse, pads and clock, and CNET, all at once. When slinkd leaves, it is the plain console again. File transfer (FILE) is not done. The testbench serves the UART with `--uart-tcp 127.0.0.1:PORT`; then `python tools/slink/slinkd.py --port tcp:127.0.0.1:PORT --slink --interactive`.

Network: `drivers/net/cpt32/` is `cnet0`, IPv4 over CNET datagrams (`doc/spec_NET_IP.md`; MTU 1024, ARP, no IPv6 or multicast). It uses the CNET expansion card if one is in any slot (`examples/wasm-cnet`, `network_segment` and `expansion_card` in `config.yaml`), otherwise SLINK, where slinkd needs `--peer` or `--multicast`. The carrier is on once the node number is acquired. Machines on one CNET segment reach each other; `tools/cnet-gateway` on the host connects them to other networks (NAT, DHCP, DNS; only to what its `--allow` permits).

```sh
ifconfig cnet0 10.0.0.1 netmask 255.255.255.0 up   # 10.0.0.2 on the other machine
ping 10.0.0.2
udhcpc -i cnet0                                    # or, with the gateway running
```

`test_net.py` runs a SLINK machine and a card machine against each other and checks the frames with a peer in Python, and runs each of them against the gateway (`SRC32_LINUX_NET_IMAGE`, a BusyBox Image without the self test).

The interactive system: `musl/make-demo-rootfs.sh` (after `build-musl.sh` and `build-busybox.sh`) builds vputest, sgctest and gldemo, adds them and `/etc/motd` to the BusyBox root file system (`make-rootfs.sh` takes `EXTRA`, a file of more cpio lines) and builds the kernel `Image` with it (`~/linux-src32-build/arch/src32/boot/Image`). BusyBox ash is `/bin/sh` on the UART and on the PCG screen (tty0); `python run.py IMAGE -i` talks to the UART shell. Checked by typing `sgctest`, `vputest` and `gldemo -s` into that shell (all pass in one session).

X Window System: `x11/` builds xorg-server (kdrive + EXA, static) with a DDX for the SGC, `Xsgc`: an 8 bpp PseudoColor screen that is one INDEX8 surface of the SGC window pool (shown with `SGC_IOC_SET_DISPLAY`, drawn by fb with the CPU and by the SGC FIFO for solid fills), the VDP CLUT as the colormap, evdev keyboard and mouse. It needs `CONFIG_NET`/`INET`/`UNIX` in the kernel (the defconfig has them). `x11/make-x11-rootfs.sh` makes the Image with Xsgc, fonts, XKB data and the test clients; in the guest `startx.sh` then `xtest`. See `x11/README.md` for how it works, the toolchain gaps (`src32-cc` works around the backend's `floor`/`ceil`/`round` crash) and what is left for Motif/CDE.

Boot from the IDC disk: `boot/boot.a` is the boot sector (BIOS loads LBA 0 to 0, R1 = drive). It copies itself to 0x00F00000, reads the header at LBA 1 (`LNXB`, version 1, size, image LBA, load 0, entry 0), reads the whole `Image` to 0 with one IDC/DMAC transfer and jumps to 0. `boot/mkdisk.py IMAGE -o linux.img [--pad-mib N]` builds the disk (boot sector, header, Image from LBA 2; the Image must be at most 0x00F00000 bytes and RAM at least 16 MiB). Run it with `python run.py --bios --disk linux.img [-i]` (IMAGE is ignored; the BIOS boots slot 0; 120 frames of POST plus about a second of HDD read). On failure the sector HALTs with R1 = 1 (header read), 2 (header check) or 3 (image read). `boot/test_disk_boot.py` checks it on all three CPUs (`SRC32_LINUX_IMAGE`).

Disk system (root file system read on demand): `make-disk.sh [ROOTFS_LIST]` builds a kernel with no initramfs (in `$KERNEL-disk-build`), turns the list into an ext4 image (`boot/mkroot.py`, needs `mke2fs` and `fakeroot`), adds a swap partition of `SWAP_MIB` MiB (default 64, 0 for none) and writes `~/linux-disk/linux.img` (`boot/mkdisk.py --root`). Only the boot sector and the kernel are loaded at boot; programs and data are read through the page cache when used. Layout: MBR and boot sector at LBA 0, header at LBA 1, kernel from LBA 2, ext4 as partition 1 from LBA 32768 (16 MiB), swap as partition 2 at the next 1 MiB boundary (`mkdisk.py --swap-mib` writes the big-endian swap header itself; `/etc/rc.sh` runs `swapon /dev/idc0p2`; `build.sh` enables `CONFIG_SWAP`, and `CONFIG_EXT4_FS` for a kernel without an initramfs). The kernel finds it from `root=/dev/idc0p1 rootwait rw` in `chosen/bootargs` of `cpt32.dts` (an initramfs kernel with `/init` ignores it). The lists come from `musl/make-rootfs.sh`, `musl/make-demo-rootfs.sh` or `x11/make-x11-rootfs.sh`; those scripts also build an initramfs Image, which the disk does not use.

```sh
musl/make-demo-rootfs.sh   # once: the programs and ~/busybox-demo/rootfs.list
./make-disk.sh             # or: ./make-disk.sh ~/busybox-x11/rootfs.list
python run.py --bios --disk ~/linux-disk/linux.img --persist -i unused
```

`run.py` works on a copy of each disk unless `--persist` is given. In the emulator, set the image as slot 0 `type: "hdd"` under `disk:` and `bios.image` in `config.yaml`; the emulator writes to the file itself. Run `poweroff` (or `sync`) before stopping the machine: after an unclean stop the kernel replays the ext4 journal at the next boot, but recent writes that were not synced can be lost. There is no `fsck` in the guest; to check on the host, copy partition 1 out (`dd if=linux.img of=root.ext4 bs=1M skip=16 count=SIZE`) and run `e2fsck -f root.ext4`.

An ext2 disk made before still boots (the kernel keeps `CONFIG_EXT2_FS` and detects the type); make a new disk with `make-disk.sh` to change to ext4. btrfs also works but reads about half as fast (memory/2026-12-22-linux-ext4-root.md). `boot/test_disk_boot.py` checks a disk given in `SRC32_LINUX_DISK`.

Status: boots to the shell and passes the self test on the scalar, cached and pipeline CPUs. Not yet tried: the JIT, other RAM sizes, modules.
