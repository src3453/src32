# CPT32 Linux で BusyBox を動かす（musl の src32 移植）

- 日付: 2026-12-20 / Issue: なし（FPGA worktree の方針で作成していない）
- 領域: tools/linux/musl、musl libc、BusyBox 1.36.1、compiler-rt

## 状態
- musl 1.2.6 に `arch/src32` を足した（`tools/linux/musl/overlay`）。静的リンクのみ。`hello`（printf・double・TLS・malloc・setjmp・stat・fork）と BusyBox 1.36.1（`defconfig` から TC と HWCLOCK を除いたもの、2 MB）が、カーネルの initramfs から動く。
- BusyBox を PID 1（`/init` は `/bin/busybox` へのリンク、`/etc/inittab`）にして、ash（対話）、awk、sed、tar、gzip、md5sum、sha256sum、fork、`/proc` を確認した。`test_busybox.py` が scalar と pipeline で通る（cached と JIT は未確認）。
- 再現手順は `tools/linux/README.md`。musl のソースは `rvemu-br` の展開済みツリー（1.2.6）を使った。

## 契約と落とし穴
- **システムコール番号表は musl の riscv32 版が雛形**。カーネルは 64-bit 時刻だけだが、musl は `SYS_nanosleep` などの 32-bit 名を `#ifdef` なしで参照する箇所があり、無いとコンパイルが通らない。カーネルは `sync_file_range2`（84）で、`sync_file_range` は無い。
- 64-bit 引数: `__SYSCALL_LL_E` は上位語が先（big-endian の union の順）、`__SYSCALL_LL_O` は前に 0 を 1 語置く（arm と同じ）。`pread64` の R4 が空きになるのはこのため。`fadvise64_64` は advice が 2 番目なので `SYSCALL_FADVISE_6_ARG`。
- `__syscall_cp_asm` は 8 引数すべてが R1–R8 に入る（スタックは使わない）。
- **この clang は OS を知らず `__linux__` を定義しない**。BusyBox は `#ifdef __linux__` で `<sys/sysinfo.h>` を読むので `free`／`uptime` が落ちる。`src32-cc` が `-D__linux__` などを足している。clang の Targets.cpp を `LinuxTargetInfo` で包めば不要になる。
- clang のドライバはリンクに gcc を呼ぶので、`src32-cc` は `ld.lld -m elf32src32` を直接呼ぶ。BusyBox の `LD` は `$(CC) -nostdlib` で、`-r`（部分リンク）が来る。
- libgcc 相当は compiler-rt の `lib/builtins/*.c` を直接コンパイルして `libclang_rt.builtins.a` にした（CMake なし）。64-bit の除算、double のソフト浮動小数（`-mcpu=cpt32` の F は binary32 だけ）が要る。静的リンクの最後に必ず付ける。
- カーネルの UAPI ヘッダは `make headers_install ARCH=src32` で sysroot に入れる（BusyBox が `<linux/kd.h>` などを使う）。`linux/pkt_sched.h` は新しいカーネルで CBQ を落としたので `CONFIG_TC` は切った。
- `settimeofday` が無い（64-bit 時刻だけ）ので `hwclock` は切った。
- `char` は符号なし（psABI）。BusyBox は問題なく動いた。
- SysV IPC の構造体（`bits/sem.h` など）は riscv32 のコピーで、big-endian のカーネルの並びと一致するか確かめていない。`long double` は 8 byte（`bits/float.h`）。

## 検証
- `SRC32_LINUX_BB_IMAGE=<Image> python tools/linux/test_busybox.py`（Image は `make-rootfs.sh` を `SELFTEST=tools/linux/musl/selftest.sh` 付きで作ったリスト）。期待値は手計算なので、バイト順の誤りがあれば落ちる。
- 未確認: スレッド（`__clone` と `syscall_cp` は書いたが動かしていない）、動的リンク、JIT、ディスク、ネットワーク、`vi` などの端末アプレットの実操作。
