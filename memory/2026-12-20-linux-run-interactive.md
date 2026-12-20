---
name: linux-run-interactive
description: tools/linux/run.py -i で Linux の PeC UART コンソールと対話する仕組みと、未確認の点
metadata:
  type: project
---

`python tools/linux/run.py IMAGE -i` は testbench を `--uart-tcp 127.0.0.1:0` で起動し、表示されたポートへ接続して端末と UART を橋渡しする（Ctrl-] で終了）。`--uart-tcp` のときテストベンチはホスト時計（60 fps）に合わせて進む。

- `--frames` は u32。大きい値（`1<<40`）はパースで panic するので `2^32-1` を渡している。
- Enter は CR のまま送る（Linux の tty が ICRNL で NL にする）。Windows は `msvcrt`、POSIX は raw モード。
- **Why:** 非対話の `--uart-rx` では、シェルへ入力を足しながら試せなかった。
- **How to apply:** カーネル Image が手元になく、橋渡し（接続・維持）までしか確認していない。Image でシェルの echo・行編集・Ctrl-C を確かめること。
