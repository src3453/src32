---
name: linux-cde-logout
description: CDE でログアウトするとコンソールに戻らない原因（Xsgc が残る・SGC が CLUT を上書き）と、直し方・確認方法
metadata:
  type: project
---

CDE の Exit で dtsession と dtwm は終わるが、**Xsgc が残り**、画面は黒のまま（UART のシェルは動く）。Xsgc を終わらせても、
**X が VDP の CLUT を上書き**したままなので、PCG コンソール（`cpt32con.c` が CLUT の 0, 2, 8, 10, 32.. 42 を使う）が見えない。

- カーネル（`~/linux-src32` の `drivers/misc/cpt32-sgc.c`）: 書き込みで open したとき CLUT（VRAM 0x12C00、768 byte）を
  `saved_clut` に保存し、release で戻す。SGC の他の登録値（SAT・GP）は以前から戻していた。
- `cde.sh`: dtsession の終了を待ち、ttsession・rpc.cmsd・rpcbind・Xsgc を止める。X が残る限り SGC は開いたまま。
- 確認: `--dump-framebuffer` は 40x30/80x30（8x8）の文字を写さない（X なしでも黒い 640x240）。ログアウト後に `pcgmode 2`
  で 640x480 にすると見える。CLUT は `devmem 0x10012C00+i*3 8` で読める（ゲストの BusyBox）。
- 同じ型の問題: SGC/VDP を握る他のクライアントが色を変えたら、release で戻す側に責任がある。

関連: [[linux-cde-panel-apps]] [[linux-pcgmode]]
