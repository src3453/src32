---
name: linux-cde-build
description: CDE 2.5.2 now cross-builds for src32 (libs, dtwm, dtsession, dtterm, dtfile...); pitfalls and what is untested
metadata:
  type: project
---

After [[linux-cxx-runtime]] and libtirpc, `make -C lib` and most of `programs/` of CDE build:
`tools/linux/x11/{build-tirpc,build-cde,make-cde}.sh`. Not run in the guest yet.

**Pitfalls:** CDE does not build out of tree (`-I../lib` in lib/tt) so `build-cde.sh` copies the tree to
`$X11_ROOT/build/cde` and configures there; configure.ac hard-codes `/usr/include/tirpc` (sed'ed to the target
prefix); `linux` must be defined (`-Dlinux=1`, GCC does in gnu mode, our clang has no OS); X11/Xos.h defines
`index()` which breaks libc++'s `variant` (so `-include fstream` first); musl has no `sys/queue.h`; libc++ needs
`LIBCXX_ENABLE_FILESYSTEM=ON` for `<fstream>` (DtMmdb); clang 22 makes old C idioms errors
(`-Wno-incompatible-pointer-types -Wno-int-conversion -Wno-implicit-function-declaration`, C++ `-Wno-register`);
XTOOLLIB from configure lacks Xt/Xm (static link checks fail), `make-cde.sh` passes it; C programs that link ToolTalk
need libc++ (`LINK_CXX=1` makes `src32-cc` add it); generators run at build time are target binaries and give empty
output (`lineToData` -> TermLineData.c: rebuilt with the host gcc in `make-cde.sh`; check for other 0-byte
generated files). The SRC32 backend now has libm libcalls for floor/ceil/round/fmod... (llvm-project).
**Not built:** dtksh (host gcc 15 vs ksh93 sources), dtappbuilder (UIL), dtinfo, dtprintinfo, dtdocbook, dtlogin.
**Next:** install dtwm+dtterm into the rootfs (strip; check the 64 MiB limit), CDE config/app-defaults under
`/usr/dt`, fonts (CDE uses bdf fonts; host bdftopcf is still a dummy), a shell for dtsession's scripts.

## Running (2026-12-21, later)
`dtwm` + `dtterm -e /bin/sh` run in the guest on Xsgc (128 MiB RAM; stripped binaries are ~6 MB each, put them into
`~/xsrc32/clients` and run `make-x11-rootfs.sh`): the CDE window frame, menu bar and scrollbar are drawn, the shell
prompt shows. dtterm needed a mounted devpts (`/dev/pts` in `musl/rootfs/etc/inittab`; "posix_openpt: No such file").
Untested: keyboard input into dtterm (the `--type` did not show), dtsession/dtfile/dtstyle, fonts (misc fallback),
64 MiB RAM, dtwm's `/usr/dt` configuration (it ran on built-in defaults).
