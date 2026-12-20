# dtsession on Xsgc (ttsession, rpcbind, /usr/dt)

`cde.sh` (tools/linux/x11/rootfs) starts rpcbind, Xsgc, ttsession and dtsession; dtsession starts dtwm. A `dtterm`
started afterwards draws with the CDE palette and takes keyboard input (`--type` reaches it). Verified on the
testbench, 128 MiB RAM, about 11000 frames after boot.

What dtsession needed, in the order the failures showed up (each one is a silent or misleading symptom):
- `/usr/dt/palettes/*.dp`, `config/C/sys.{resources,font,session,dtwmrc}`, `app-defaults/C/Dtsession`: `stage-dt.sh`
  copies them from the build tree. Without Default.dp dtsession prints "error opening /usr/dt/palettes/Default.dp".
- ToolTalk: dtsession shows its own dialog "desktop messaging system could not be started" when ttsession is not
  running. ttsession (`-S` = stay in the foreground, `-s` = silent) logs only to syslog, so it exits with no output
  (start `syslogd -O /tmp/syslog` to see it). In order it needed:
  1. a host name that resolves (`hostname src32`, `/etc/hosts`) and a loopback interface (`ifconfig lo up`);
  2. `/etc/netconfig` (libtirpc: "failed to open /etc/netconfig"), `/etc/services` with `sunrpc` (rpcbind's
     getaddrinfo "Unrecognized service" then segfaults), `/etc/rpc`;
  3. rpcbind (`build-rpcbind.sh`, 1.2.7, static, `--with-rpcuser=root`), run with `-f`, and `/var/run`;
  4. `/etc/mtab` -> `/proc/mounts`: `_Tt_file_system::findBestMountPoint` dereferences a null entry when the
     mount table is missing (SIGSEGV, addr 0x1c).
- dtsession starts the window manager as `/usr/dt/bin/dtwm`: `stage-dt.sh` links `/usr/dt/bin/<client>` to `/bin/<client>`.
- `debug/segv.c`: link it into a guest program (`LIBS=... segv.o`) and a SIGSEGV prints the registers; for src32
  `__gregs[32]` is the PC and `[31]` the return address. Look the address up with `llvm-nm -C | sort` on the
  unstripped binary (there is no llvm-symbolizer in the build). The kernel prints nothing for user faults.

Not done: the front panel and workspace switcher (need `/usr/dt/appconfig/types/C/*.fp`, dtwm's FP definition, and
dtfile/dtstyle actions; the root window stays black), `ksh` (dtsession's startup scripts, dtksh), CDE bitmap fonts,
locale (`Warning: locale not supported`), 64 MiB RAM.
