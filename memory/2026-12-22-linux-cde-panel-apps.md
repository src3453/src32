---
name: linux-cde-panel-apps
description: CDE のパネルからアプリが起動しない原因（dtexec・本体・tt 型・app-defaults の欠落）と、testbench でパネルをクリックする手順
metadata:
  type: project
---

[[linux-dtsession]] の時点では dtsession・dtwm・dtterm しかイメージに入っておらず、パネルの全ボタンが無反応だった。
エラー画面も出ないので原因が分かりにくい。必要なもの:

- `/usr/dt/bin/dtexec`: COMMAND アクション（Terminal など）はすべてこれ経由。無いと端末も起動しない。
- 本体: `make-x11-rootfs.sh` がビルドツリーから `$X11_ROOT/clients` へコピーする（手で置かない）。
- TT_MSG アクション（File Manager、Text Editor、Trash、Mailer）: ptype を `tt_type_comp -d system` で登録する（`cde.sh`）。
- app-defaults（Dtstyle, Dtfile, Dtmail...）: 無いと Style Manager の幅が潰れ、dtmail は起動直後に黙って終了する。
- dtmail は setgid `mail`（gid 12）でないと拒否する。dtcm は `rpc.cmsd` が要る。
- Application Manager は `/var/dt/appconfig/appmanager/$DTUSERSESSION` 内の、アクション名の実行可能ファイルを表示する。
- ログイン時の dtfile・dthelpview の自動起動は `stage-dt.sh` が外す（640x480 ではパネルが隠れる。ヘルプ本文も無い）。

**検証**: `tools/linux/run.py` の `boot(bios=True, disks=[img])` で 1500 frame に `cde.sh`、17500 frame に
`--mouse F:rel:dx:dy`（開始位置 320,240、加速なし）→ `F+60:button:0:1` → `F+120:button:0:0`、`--dump-framebuffer`。
パネル中心 y≈453。File Manager x=120、Editor 160（上の矢印 y=426 で Terminal のサブパネル）、Style 480、
Application Manager 520、Trash 600。1 回 2〜4 分で、並列に流せる。ディスクは自動でコピーされる。

未対応: 印刷、ヘルプ、Information Manager。GUI（`cpt32`）での操作は未確認。時計は 1970 年になる。
