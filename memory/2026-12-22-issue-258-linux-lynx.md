# CPT32 Linux の Lynx（HTTPS 対応） (#258)

- 実体は `cpt32-linux-tools/lynx/`（`fetch.sh` → `build.sh` → `make-lynx-disk.sh` か `boot/add-to-disk.sh`）。ncurses、OpenSSL、zlib を静的リンクする。使い方と注意は同じ場所の `README.md`。
- 落とし穴:
  - OpenSSL は既定で `-fPIC` を付ける。SRC32 の PIC コードは大きく、`curve25519.c` が "branch offset out of range" になる。`no-pic` で通る。
  - `src32-cc` は `-nostdinc` なので `<stdatomic.h>` がない。`-D__STDC_NO_ATOMICS__` で避ける。
  - RTC の既定（`virtual`）は 1970 年から始まるので、証明書がすべて「まだ有効でない」になる。`rtc: source: realtime` が要る。
  - TLS ハンドシェイクは 48 MHz で約 1.5 秒かかる。それを待たずに切るサーバー（lynx.invisible-island.net の CDN）では時々失敗する。ゲートウェイの不具合ではない（ホスト側のソケットに先に FIN が来る）。`lynx -dump` は SIGPIPE を無視しないため、このとき無言で status 141 になる。
  - BusyBox init は tty0 のシェルにもシリアルコンソールの TERM を渡すので、画面が白黒になる。`/etc/profile` で `/dev/tty[0-9]*` を `TERM=linux` にした。
  - `debugfs` の `mkdir` を既存のディレクトリに使うと ext4 が壊れることがある。`add-to-disk.sh` は存在を調べてから作り、`e2fsck -fn` が通ったときだけイメージへ書き戻す。
- 確認: `SRC32_LINUX_LYNX_DISK` を指定して `python -m unittest discover -s lynx`（cpt32-linux-tools で実行。ホスト内のサーバーだけを使う）。
