---
name: linux-motif-xt-mwm
description: Xt/Motif 2.3.8/mwm cross-built for src32 and running on Xsgc; build quirks and what is left for CDE
metadata:
  type: project
---

libXt/Xmu/Xpm/ICE/SM/Xext/xbitmaps (autotools, `xorg_cv_malloc0_returns_null=no` because the check cannot run when
cross compiling) and Motif 2.3.8 (`tools/linux/x11/build-motif.sh`) build for src32 and run on [[linux-xserver-sgc]]:
`motiftest` draws Label/PushButton/ToggleButton correctly and `mwm` decorates it.

**Pitfalls:** Motif configure needs `ac_cv_func_setpgrp_void=yes`, `ac_cv_func_memcmp_working=yes` and the
`ac_cv_file__usr_X*` answers preset; `config/util/makestrs` must be a host build (`gcc -std=gnu89`) or make
fails with "Exec format error"; sources lack `<string.h>` (`-include`); mwm needs
`-Wno-incompatible-function-pointer-types` for XtSetErrorHandler; libXpm's `sxpm` needs gettext, so only
`src include` are built (`AT_DIRS`).

**Next:** mwm `system.mwmrc` and `.Xdefaults`/app-defaults, more fonts, UIL, then CDE (ksh93, tirpc, tcl, dtwm).
**Verification:** testbench only; framebuffer dump with mwm+motiftest checked by eye. A client that exits
removes its window, so dump while it is still running.
