# Linux 移植の立ち上げ (arch/src32)

- 日付: 2026-12-20 / Issue: なし（作成していない）
- 領域: Linux カーネル移植、tools/linux、LLVM SRC32 ターゲット

## 状態
- Linux 6.18.69 を WSL `~/linux-src32`（branch src32、未コミットだった arch/src32 一式）に置いた。MMU あり（VCTL.SEN で S モードも仮想記憶）。
- WSL ネイティブの LLVM（`~/llvm-src32`、branch src32 の `07340ca9f` 以降）で `cpt32_defconfig` → `vmlinux` → `Image` まで通った。
- testbench（`--cpu pipeline`、RAM 64 MiB）で起動し、`Linux version ...` を出した。その直後 `mm/ioremap.c:23` の WARNING（`generic_ioremap_prot`）で、PC 0xC025C204 から先に進まず `program did not halt`。**/init の実行までは未到達**。tools/linux/init は未実行。

## 落とし穴
- Kconfig の compiler 検出は `clang --version` と `clang -E` を `--target` なしで呼ぶ。`<llvm>/bin/clang.cfg` に `--target=src32` を 1 行置くと通る。
- WSL の LLVM ビルドは、バックエンド変更（`` ` `` 区切り文字、分岐緩和）より前の tree でビルドを始めると古いまま。`.section ... ` ... のような inline asm（EXPORT_SYMBOL）が "expected end of directive" になる。pull 後に再 make する。
- asm-offsets は `<generated/asm-offsets.h>`。
- generic entry には `asm/entry-common.h`、`on_thread_stack()`（asm/stacktrace.h）、`arch_syscall_is_vdso_sigreturn`、`HAVE_SYSCALL_TRACEPOINTS`、`PTRACE_SYSEMU*` が要る。mm には `asm-generic/mm_hooks.h`。
- tools/linux/run.py の既定 CPU は非 JIT の `pipeline`（testbench が jit ビルドでないと `--cpu jit*` は panic する）。

## 次にやること
- ioremap WARNING の原因（`ioremap` の呼び出し元と `PCI_IOBASE`/`IOMEM` 範囲）を調べ、/init 到達まで進める。
- init の SELF TEST を通し、tools/linux のテストと README を足す。
