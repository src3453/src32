# X Window System on SRC32 Linux (Xsgc)

An X server for the CPT32 SGC: xorg-server 21.1.15 (kdrive + EXA) with a new DDX, `ddx/sgc/`, that
draws on `/dev/sgc`. Everything is static, built with the SRC32 clang against the musl port
(`tools/linux/musl`). Goal: Motif and CDE. Status and the road there are at the end.

## How the screen works

- 8 bpp **PseudoColor**. The screen is one INDEX8 surface (640x480 or 320x240) in the SGC window pool
  (VRAM 0x240000-0x3FFFFF). `/dev/sgc` maps the pool, `SGC_IOC_SET_TARGET` points the FIFO at a surface
  and `SGC_IOC_SET_DISPLAY` (new) shows one, so the CPU (fb) and the SGC draw into the visible surface.
- The colormap is the VDP CLUT (`SGC_IOC_SET_CLUT`, RGB888, 256 entries): `putColors` writes it.
- **Pixel 0 is transparent** on the SGC (the layer below shows through). `sgcCreateColormap` makes pixel 0
  a private black cell in every PseudoColor colormap, so no client gets it (black and white are 1 and 2).
- **EXA** with `EXA_OFFSCREEN_PIXMAPS`: the pool after the screen holds pixmaps. Accelerated by the SGC:
  solid rectangles (`RECT`: PolyFillRect, solid spans, window backgrounds), into the screen or any pixmap in
  the pool, and **core-font text** (`sgctext.c`: PolyText/ImageText). Each glyph bitmap is expanded once into an
  8-bit alpha image in a 192 KiB atlas at the end of the pool (cache keyed by the glyph bits' address and a
  checksum) and drawn with one `BLIT` in the foreground color (one ramp step, so any alpha draws it); ImageText
  adds a `RECT` for the background. Only strings wholly inside the clip region, GXcopy/solid/full plane mask on
  an 8 bpp drawable in video memory are taken; the rest is fb. Everything else is fb on the mapped memory; EXA waits for the FIFO (`WaitMarker`, which is
  `SGC_IOC_WAIT_IDLE`) before the CPU touches it.
- Cursor: drawn by mi (software, save-under). The SGC sprites sit *under* the FIFO plane, so they cannot
  be a cursor.
- Input: evdev of `drivers/input/keyboard/cpt32_keys.c` (keyboard: keycode + 8, as XKB `evdev`; mouse:
  REL_X/Y, three buttons, wheel as buttons 4/5). The first keyboard and mouse found are used.

## Build (Linux/WSL, after `musl/build-musl.sh` and `musl/build-busybox.sh`)

```sh
./fetch.sh               # sources, meson, ninja, pkgconf (host), Ubuntu fonts and XKB data (no root needed)
./build-deps.sh          # xorgproto xtrans libXau libxcb libX11 libxkbfile zlib libfontenc libXfont2 pixman libsha1 xkbcomp -> $X11_ROOT/prefix
./build-xserver.sh       # Xsgc (setup and ninja; `setup` recreates the patched copy of the source)
./make-x11-rootfs.sh     # BusyBox + Xsgc + xkbcomp + fonts + XKB + clients, and the kernel Image (prints its path)
python ../run.py IMAGE -i          # then in the shell: startx.sh; xtest
```

`X11_ROOT` (default `~/xsrc32`) holds `dl src tools host prefix build xserver-src`. Kernel needs the
`SGC_IOC_SET_DISPLAY` ioctl and `CONFIG_NET`, `CONFIG_INET`, `CONFIG_UNIX` (the defconfig has them).
`rootfs/startx.sh` starts `Xsgc :0 -nolisten tcp -noreset -br` and waits for the socket.

## Tests

`clients/xtest.c` (Xlib): depth, visual, black/white are not pixel 0, `XAllocColor`, window, fills, line,
text (`fixed`; the same string drawn by BLIT and by fb with GXxor must match pixel for pixel), image text, `XCopyArea`, a pixmap, all read back with `XGetImage`. `clients/xevents.c` prints key, button
and motion events. Boot the Image on the testbench:

```sh
python tools/linux/run.py IMAGE --frames 5200 \
  --input "900=. startx.sh >/dev/null 2>&1; xtest 1 2>&1\n" --input "1900=xevents 60 &\n" \
  -- --type 2800=ab --mouse 3000:rel:30:20 --mouse 3100:button:0:1 --mouse 3200:button:0:0 --dump-framebuffer x.ppm
```

Expect `xtest: ok`, then `KeyPress keycode 38 keysym a` and the pointer at 350,260. The Xsgc log is
`/tmp/Xsgc.log`; it ends with how many fills went to the SGC. X starts in about a second of guest time
(the guest xkbcomp prints keysym warnings; they are not fatal).

## Toolchain gaps found on the way

- The SRC32 backend dies with `unsupported library call operation` on `floor`, `ceil`, `rint`, `round`,
  `trunc`, `fmax`, `fmin` (and the `f` forms). `musl/src32-cc` passes `-fno-builtin-*` for them, so the call
  goes to musl's libm. A fix in the backend would remove that.
- `-fPIC` (meson's default for static libraries) produced `branch offset out of range` in pixman; the cross
  file sets `b_staticpic = false`.
- `src32-cc` now compiles `.c`/`.S` on the link line (configure's "does the compiler work"), and
  `x11/ranlib` stands in for the missing `llvm-ranlib`.

## Not done yet (the way to Motif / CDE)

1. **Speed up what the SGC can do**: text with a clip that cuts the string (one BLIT per clip box), lines and polygons (`LINE`, `TRIANGLE`; X's line rules differ from Bresenham, so
   only where they agree), `CopyArea`/scrolling by the DMAC BitBlt (`doc/spec_BMC_DMAC.md`; the SGC cannot
   copy) as a dmaengine interleaved transfer behind an ioctl.
2. **More of the protocol the toolkits use**: MIT-SHM (needs `/dev/shm`; fb on the pool already is cheap),
   RENDER is built but unaccelerated, XTEST, Xinerama no. Fonts: only a few misc PCFs are shipped; CDE wants
   the 75/100 dpi families and its `dt` aliases.
3. **Clients**: libXt, libXmu, libXpm, libXext, libXi, libICE/SM (needed by Xt and CDE's session manager),
   then Motif (libXm, needs a `uil`/`mwm`), then CDE (cdesktopenv: ksh93, tcl, tirpc, `dtwm`, `dtsession`,
   `dtterm`...). CDE is the large part: its build wants a native toolchain for many generators and ships
   about 100 programs; the guest is 64 MiB.
4. 320x240 is only the SGC's other mode; CDE needs 640x480 (done) and a window manager (`mwm` first).
5. VT/console: the PCG console still receives the keys; X should take the keyboard (`KD_GRAPHICS`, `K_OFF`).
6. Real hardware ordering: the driver waits for idle before the CPU reads (`WaitMarker`), but this was only
   run on the emulator, where the FIFO executes at the last word.

## Xt and Motif

`build-deps.sh` also builds xbitmaps, libXext, libICE, libSM, libXt, libXmu and libXpm; `build-motif.sh`
cross-builds Motif 2.3.8 (static `libXm`, `libMrm`, and the window manager `mwm`, copied to `$X11_ROOT/clients`
and so into the rootfs). `clients/motiftest.c` is the smoke test: a MainWindow with a Label, PushButton and
ToggleButton. Start the server, then `mwm &` and `motiftest 1000 &`; mwm frames the window with its title bar.
Motif's host tools (`makestrs`) are built with `gcc -std=gnu89`; the target is compiled with
`-include string.h -include stdlib.h` because Motif 2.3.8 omits those includes.
Not done yet: mwm's `system.mwmrc` (it runs on built-in defaults and warns), UIL, Xft/fonts beyond `misc`, CDE.

## CDE (work in progress)

`build-tcl.sh` and `build-cde.sh` get as far as a configured CDE 2.5.2 tree (host autotools are built into
`$X11_ROOT/host`; jpeg, Xrender, Xinerama, Xdmcp, Xfixes and Tcl are built for the target). `make` in `lib/`
stops at **ToolTalk (`lib/tt`, C++ with ONC RPC) and DtMmdb (C++)**: DtSvc, DtHelp, dtwm and everything else
link against them. What is missing is a C++ runtime for src32 (libc++/libc++abi, exceptions) and libtirpc.
Also missing: ksh93 (the session and login scripts), a host `bdftopcf`/`mkfontdir`/`sessreg`, and PAM
(`dtlogin`). See `memory/2026-12-21-linux-cde.md`.

### CDE status (update)

`build-tirpc.sh` (libtirpc; `fetch.sh` also fetches the BSD `sys/queue.h`), `build-cde.sh` (configures and copies the
tree: CDE needs an in-tree build) and `make-cde.sh [-C dir]` build ToolTalk, DtSvc, DtWidget, DtHelp, DtTerm... and
`dtwm`, `dtsession`, `dtterm`, `dtfile`, `dtstyle`, `dtpad`, `dtcm`, `dtmail`, `dtcalc`, `dtaction` for src32. Not built:
dtksh (ksh93 does not build with the host gcc), dtappbuilder (needs UIL), dtinfo, dtprintinfo, dtdocbook, dtlogin.
Nothing of CDE has run in the guest yet.

### The front panel's applications

`make-x11-rootfs.sh` takes dtexec, dtaction, dtfile, dtpad, dtstyle, dtcalc, dtcm, dtmail, dticon and
rpc.cmsd from the tree of `make-cde.sh`. dtexec runs every COMMAND action (Terminal ...); dtfile and dtpad
are started by ToolTalk from the process types that `cde.sh` compiles with `tt_type_comp`. These programs
are about 60 MB, so use the disk image (`../make-disk.sh ~/busybox-x11/rootfs.list`);
`CDE_APPS=0` leaves out all but the desktop, dtterm and dtexec for the initramfs `Image`.
Not there: printing (DtPrint), the help viewer and volumes, Information Manager.

