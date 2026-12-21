# CPT32 Linux の SLINK ドライバと IP over CNET（Issue 252）

カーネルツリー（WSL Ubuntu の `~/linux-src32`、branch src32）に `drivers/tty/serial/cpt32_slink.c`（UART ドライバの一部）と `drivers/net/cpt32/`（`cnet0`）を足した。契約は `doc/spec_SLINK.md` §15 と `doc/spec_NET_IP.md`。

- **ロック**: SLINK の状態はすべて UART の port lock で守る。ロック中に printk や他ドライバを呼ぶとデッドロックするので、CNET は tasklet、PERIPH・時刻・WINSIZE は workqueue へ渡す。順序は「CNET ノードのロック → port lock」。逆に取らない。
- **UART の IRQ は probe で取る**（以前は tty の open 時）。端末を閉じていても SLINK を受けるため。閉じている間の文字は tty のバッファに溜め、open で流す。
- IRQ 3 は PeC 入力と共有のエッジなので、片方が High のままだと UART の到着が失われる。SLINK のタイマー（互換モード 50 ms、SLINK 中 1 jiffy）が FIFO を読んで救う。
- **ホストは CNET ドライバの登録より先に接続してくる**。登録時に回線を互換モードへ落とすと、ホストが送りかけのフレームが端末の入力（`^C` を含むごみ）になる。落とさずに CNET を最初から CHANNELS に立て、NETINFO を登録まで保留する。
- 割り込み禁止中に socket 付きの skb を `kfree_skb` しない（`dev_kfree_skb_any` を使う）。
- `node_set_state` などは `linux/nodemask.h` と衝突する（ソフトウェアノードの関数は `soft_`）。6.18 の `header_ops.parse` は `net_device` も取る。
- testbench の起動は実時間の数倍遅く、無音の区間（initramfs の展開など）が 5 秒を超えると slinkd が `link lost` を出して自動で再接続する。不具合ではない。同じ理由でゲストの時計は負荷中に遅れる。
- 端末のテストは、入力のエコーと readline の折り返しに惑わされないよう、シェルに計算させた目印（`S$((40+1))S`）で挟む。
- 性能（testbench、pipeline）: ping 約 26 ms、TCP 約 33 KiB/s。

未対応・未確認: FILE チャネル（Linux 用のファイルサーバー）、外部の IP へのゲートウェイ、DHCP、Tang の実機、JIT の CPU、`cpt32` の GUI。`test_net.py` は pipeline だけで実行した（`LINUX_TEST_CPU` で変更できる）。

検証:

```
ROOTFS_LIST=~/busybox-src32-build/rootfs.list OUT=~/linux-src32-net-build tools/linux/build.sh   # WSL
SRC32_LINUX_NET_IMAGE=<Image> python -m unittest discover -s tools/linux -p test_net.py -v
```

回帰は `test_boot.py` と `test_busybox.py`（イメージの環境変数がないと skip になる）。
