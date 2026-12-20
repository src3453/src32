---
name: linux-cxx-runtime
description: C++ runtime (libunwind, libc++abi, libc++ with exceptions) for src32 Linux: what had to change in LLVM/clang and how to build it
metadata:
  type: project
---

`tools/linux/musl/build-libcxx.sh` builds static libunwind, libc++abi and libc++ (exceptions + RTTI) into
`~/cxx-src32-build/install`; `src32-c++` (a copy of `src32-cc`, selects clang++ by its name) compiles and links
with them (`--eh-frame-hdr` is needed: libunwind finds FDEs through PT_GNU_EH_FRAME). Tests:
`tools/linux/musl/tests/{cxxtest,cxxtest2,unwtest}` (run in the guest; `cxxtest: ok` is the pass line, also -O2).
Follows [[linux-cde-blockers]]; ToolTalk in CDE needs this.

What was missing or wrong (all in the llvm-project checkout, not in this repo):
- backend: no `getExceptionPointerRegister/SelectorRegister` (ISel assert "Already initialized this value register"):
  now R1/R2; no libcall name for `_Unwind_Resume` (it became the symbol `__unnamed_1`); the CFI after `FP = SP+size`
  said `CFA = R29 + size` but FP already is the CFA, so every FP frame skipped frames (`CFA = R29 + 0` now).
- clang `SRC32TargetInfo::getEHDataRegisterNumber` returned -1 (= UNW_REG_IP in libunwind: the exception pointer
  was written into the PC); now 1 and 2.
- libunwind port (copied from or1k): `Registers_src32` (R0-R31 + DWARF 32 = PC, SP = R28), asm save/restore,
  `_LIBUNWIND_CONTEXT_SIZE 17` / `CURSOR_SIZE 23` (**exact** sizes in uint64 units: native-only builds use `==`),
  `SEPARATOR` is a backquote because `;` starts a comment in the SRC32 assembler, and `__src32__` had to be added
  to the arch list in `config.h` that defines `_LIBUNWIND_BUILD_ZERO_COST_APIS` (else `_Unwind_Backtrace`,
  `_Unwind_GetCFA` and friends silently vanish).
- libc++ build wants `-D_GNU_SOURCE` for musl (`nanosleep`, `syscall`, `Dl_info`).
**Not done:** libc++ filesystem/random_device are off; no threads test; the guest runs it only on the testbench.
**Next:** libtirpc (ToolTalk's RPC), then retry `make -C lib` of CDE.
