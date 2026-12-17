# サブ CPU のエミュレータ実装（`src/devices/subcpu.rs`）と BIOS 表示

仕様は `doc/spec_SubCPU.md`（システム）と `doc/spec_CPU_u.md`（ISA）。設計判断の理由は `2026-12-17-subcpu-system-spec.md`。Issue は FPGA 専用 worktree の方針により作っていない。

## 構造と契約

- `SubCpuShared`（`Rc<RefCell<..>>`）が、コア・専用 SRAM・許可窓・ポート・メールボックスを持つ。メイン側のデバイス（`0x80070000` の制御、`0x80080000` の SRAM 窓）は、この同じ状態へのビュー。`Bus` はもう 1 つの `Rc` を持ち、`advance_system_cycles` のたびに `run_to(system_cycles)` で追いつかせる。
- **コアは 4 システムサイクルにつき 1 サブクロックを実行する。** 余りは繰り越し、命令は残高を使い越してよい（`balance`）。命令コストは名目値（`COST_*`）。調停が無効（BMC `CONTROL` = 0）のときの窓アクセスは `Stall`: そのクロックは捨て、命令は再試行される。
- **サブ CPU が動いている間も、メインの高速モードは止めない。** かわりに `Bus::cycles_until_next_event` が、実行可能なサブ CPU がいる間は 256 サイクル以内を返す。`quiet_cycles`（スピン早送り）、`tick_relaxed_devices`（待機窓）、`advance_halted`（`HALT` の早送り）と JIT の `native_idle_budget` は、すべてこの値で上限が決まる。**新しい早送り経路を足すときは、サブ CPU の事象をここへ反映すること。**
- サブ CPU のバスアクセスは `Bus::sub_beat`（`SubBus` の実装）。`execute_dma_op` とは別: DMAC の許可対象（メモリ専用）より広く、SGU などの MMIO にも出る。許可対象は `target_allowed`（BMC、サブ CPU 自身、BIOS ROM、CPU 予約領域は常に不可）。IDC の `DATA` を含む beat は不可。書き込みは DMAC と同じく Main RAM（`< 0x0100_0000`）で L1 の index を無効化し、`effectful_accesses` を進めてスピン検出が「何も変わらない」と誤判定しないようにする。
- メイン向けの割り込みは IRQC の source 13（`refresh_device_irqs` のマスクは `0x3FFE`）。
- `Bmc` は `priorities` が 9 要素、`sub_present`、`FEATURES`（`0x08C`）、`MASTER_PRIORITY[8]`（`0x0A0`）。`grant()` は ID 0–7 だけで、ID 8 の調停・競合は再現しない（spec §8）。

## 落とし穴

- メイン側レジスタは `Device::write` が 1 byte ずつ来る。**lane 3（最下位 byte）を最後に書く前提**の W1C・doorbell・`CONTROL` は、`write_u32_be` の順序に依存する。窓レジスタなど複数 byte の値は byte ごとに合成する。
- サブ側ポートは 32 bit アクセスだけ（byte／halfword はバスエラー）。ベクタスロットは byte／halfword の読み書きが可能（read-modify-write）。
- `target/release/src32_testbench` が古いと、Python のテストが拾って新しい機能を認識しない。`SRC32_TESTBENCH` で最新のものを指定する。`bios/test_bios_post.py` と `tests/subcpu_guest` が該当する。
- `cow::tests::rejects_crc_sequence_range_and_base_mismatch`（`cargo test --lib`）は、この変更とは無関係に失敗する（変更を退避した HEAD でも再現。一時ファイルの削除で `NotFound`）。

## BIOS

`bios/main.c` の POST が `Main CPU: SRC32 @48MHz` と、`bmc_has_subcpu()` で分けた `Sub CPU: SRC32u @12MHz SRAM=64K OK`／`Sub CPU: none` を表示する。サブ CPU のレジスタは `FEATURES` で存在を確かめてから読む（未割り当てはバスエラー）。`assets/bios.rom` は `python bios/build.py` で作り直した（ROM は 22092 byte）。`sol/bios.sol`（旧版）は変更していない。

## 検証

```
cargo test --test subcpu                       # コア、許可窓、ポート、BMC/IRQC
python -m unittest discover -s tests/subcpu_guest   # メイン CPU 4 種のゲストから通しで
python -m unittest discover -s bios            # POST の CPU 行（SRC32_TESTBENCH を最新に）
```

実行していない: FPGA（未実装）、`jit` feature の実行（コンパイルのみ確認）、Foundation 側のテスト。
