---
name: linux-pec-rng-rtc-mouse-pad
description: SRC32 Linux の PeC TRNG（hwrng）、RTC、マウス・ゲームパッドのドライバと落とし穴
metadata:
  type: project
---

Linux カーネル（`~/linux-src32`、WSL **Ubuntu** ディストロ。既定の PCMClawUbuntu には無い）に次を足した。

- `drivers/char/hw_random/cpt32-rng.c`（`cpt32,pec-rng`、reg 0x80040010）: TRNG だけを hwrng にする。PRNG は seed 可能な GFSR なので出さない。32-bit 読みの lane 0 で 1 語進む。`quality=1000`（エミュレータはホストの乱数）で、起動時に `crng init done` になる。
- `drivers/rtc/rtc-cpt32.c`（`cpt32,pec-rtc`、reg 0x80040200、IRQ 4）: 64-bit 秒（LO を読むと HI をラッチ）、set_time は CTRL.SET_ENABLE の間に LO・HI を書く、アラームは LO・HI を書くと arm。時刻源（CTRL.REALTIME）は変えない。既定は仮想時間で 1970 年から始まる。
- `cpt32_keys.c` を拡張: マウス（相対移動・ホイール・ボタン 0..4）の input デバイスと、ゲームパッド 4 slot 分の input デバイス（十字は ABS_HAT0、トリガーは符号なし ABS_Z/RZ）。

**Why / 落とし穴:**
- RNG の 0x10〜0x2F は UART の領域（0x80040000、0x40 byte）の中なので `devm_ioremap` だけで、領域を要求しない（キーボードと同じ）。
- IRQ 4 はタイマーと共有。タイマー側ハンドラは常に IRQ_HANDLED を返すので、RTC は STATUS bit0 を見て自分のときだけ処理する。
- `wakealarm` の sysfs は `device_init_wakeup()` が無いと出ない。
- `range_max` は `time64_t`（符号付き）なので U64_MAX は不可。2^40-1 にした。
- busybox に `hwclock` が無いので set_time は未確認（`date -s` は RTC に書かない）。alarm は wakealarm で確認済み。
- 検証は `run.py ... -- --mouse FRAME:rel:5:-3 --pad FRAME:0:connect --pad FRAME:0:button:0:1` で入力を注入し、`od /dev/input/eventN`。devtmpfs は自動マウントされているので `mount` は要らない。パッドは `connect` しないとイベントが出ない。
- Windows の PowerShell から WSL ツリーのイメージを `\\wsl$\Ubuntu\...` で run.py に渡す（testbench は Windows の exe）。

**How to apply:** DT に新ノードを足すときは領域が UART／PeC の既存ノードと重ならないか確認する。**未確認:** GUI での実機入力、set_time、他の CPU（scalar／cached）。

関連: [[linux-pcg-keyboard-console]]