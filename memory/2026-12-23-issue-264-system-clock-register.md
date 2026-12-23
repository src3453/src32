# システムクロックをゲストから取得する（BMC SYSTEM_CLOCK）

- 契約: BMC `0x80060090`（RO、Hz）が `sys::master_clock()`（`cpu.clock_mhz`）を返す。旧ハードウェアの未定義オフセットは 0 なので、0 は 48 MHz とみなす。仕様は `doc/spec_BMC_DMAC.md` §1.6。
- ゲストは `bmc_system_clock_hz()`（C）か `cpt32::bmc::system_clock_hz()`（Rust）を使う。Foundation のユーザープログラムは MMIO を読まず `sys_info(2)` の `clock_hz` を使う。
- Foundation の tick 周期は起動時にこの値から求める。以前は 480,000 cycle 固定で、`cpu.clock_mhz: 100` では tick が約 208 Hz になり、OS の時間が約 2 倍で進んでいた。定数 `FND_TICK_CYCLES` は廃止した。
- SGUB v4 の `frame_period` はファイル形式の時間単位（1/48,000,000 秒）で、実際のクロックによらない。PeC タイマへ設定するときは `SYSTEM_CLOCK` で換算する。
- `kernel/sched.c` はホストテスト（`foundation/tests/cpu`）が `FND_REG32` だけを差し替えて include する。BMC を読むのは `sched_timer_start` だけにし、`sched_cpu_snapshot` は保存済みの値を返す（snapshot で MMIO を読むとホストで落ちる）。
- `bios/main.c` を変えたら `python bios/build.py` で `assets/bios.rom` も更新する。
- 検証: `cargo test --lib bmc`、`python3 -m unittest discover -s bios`、`test_toolchain.ToolchainTests.test_foundation_phase1_kernel`、`foundation/tests/shell -k another_system_clock`（後の 2 つは 100 MHz でも実行する）。
