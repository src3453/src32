# 例外ベクタを命令 slot に変更（SRC32 Revision 4.0）

Issue #240。`0xFFFF0004/08/0C` は IRQ slot と同じく命令を 1 つ持つ。リセット時は `HALT`。

- slot は通常 `JR R30`。S の R30 は全 slot で共有なので、`irqc_dispatch` と `syscall_dispatch` の両方があるときは `__llvm_src32_trap_entry` が CAUSE bit 31 で振り分ける。
- ハンドラがない例外では `HALT` を実際に実行するので、停止時の PC は slot + 4（以前は slot 自身）。
- 例外 slot の直後 `0xFFFF0010` と IRQ slot の直後 `0xFFFF0140` は未割り当て。パイプライン CPU は `JR` の後ろを先読みするので、fetch のバスエラーは `IfId::fetch_fault` に載せ、commit まで例外にしない。RTL でも同じ注意が要る。
- 実機の RTL は番地方式のまま。新しい `backend.py` で作ったカーネルは、RTL を直すまで実機で動かない。古いカーネルのイメージも新しいエミュレータでは動かないので、作り直す。
- 検証: `cargo test --features jit --test cpu_privilege --test cpu_vm --test cpu_select --test cpu_atomic --test cpu_fpu`、`test_toolchain.py` の `-k syscall -k irq -k kernel`、`foundation/tests/shell` と `foundation/tests/disk`。
- 変更前から失敗していたもの: `test_foundation_phase1_kernel` と `test_foundation_vm_kernel`（`slink_tick` が未定義）、シェルの `test_exit_restarts_shell` と `test_top_*` 2 件。
