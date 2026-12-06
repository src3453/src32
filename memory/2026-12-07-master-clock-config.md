---
name: master-clock-config
description: cpu.clock_mhz でマスタークロックを設定する仕組みと SDRAM との関係
metadata:
  type: project
---

`config.yaml` の `cpu.clock_mhz`（1..400、既定 48）が実行時のマスタークロック。`sys::master_clock()`（AtomicU32）を `AnyCpu::new_configured` が設定し、`cycles_per_frame` と PeC タイミング（`devices/pec/timing.rs`）が読む。`sys::MASTER_CLOCK` は既定値の定数で、実行時の値ではない。

**Why:** SDRAM モデル無しでもクロックを変えたいという要望。以前は `sdram.clock_mhz` が cycles_per_frame だけを変え、PeC は 48 MHz 固定だった。
**How to apply:** 実行時のクロックには `master_clock()` を使う。`sdram.clock_mhz` は省略で `cpu.clock_mhz` に従い、両方指定で値が違うとエラー。VDP の `VDP_CLOCK` 等の定数は未使用の参照値。
