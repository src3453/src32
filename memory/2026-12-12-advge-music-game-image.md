# advge の BGM と単体ゲームイメージ（`boot/build.py --game`）

- BGM は `/bin/sgubplay.wax -b FILE` の子プロセスです。libadvge（WAL）は静的変数を持てず、`sgub.c` は静的なプレイヤー状態を持つので、エンジン内にはリンクできません。
- カーネルは親が終わっても子を止めません。`-b` のプレイヤーは 1 秒ごとに親の状態を確認して終わります（`sys_info` の SELF と PROCESSES）。この経路の「親が異常終了したら止まる」は自動テストがありません。
- **`/dev/sgu` を開くと全チャンネルが止まります**。カーネルの `silence()` が `PCM_CONTROL` に 0 を書き、エミュレータはこれで波形テーブルのチャンネルも inactive にします。`PHASE_RESET` では戻りません。`PCM_CONTROL` の bit0 に 1 を書かない SGUB は、`sgubplay` では無音になります（デモ曲は `make_demo.py` の `theme()` で書いています）。
- 「無音」の切り分けは、testbench の `--dump-audio`（48 kHz stereo s16le）と `--expect-final-mem-u8`（SGU レジスタの値）で行います。レジスタが正しくても無音のことがあります。
- testbench は `--allow-running` の実行で画面の左上 320×240 が真っ黒だと失敗します。背景のない画面を音声だけ確認するときは `--skip-render-checks` を付けます。
- `--game` のカーネルは `slink.c`・`cnet.c`・`cnet_soft.c`・`vpu.c`・`pec.c` を `kernel/minimal.c` に置き換えます。**これらのドライバに、他のカーネルファイルから呼ぶ関数を足したら `minimal.c` にも足してください**。足さないと `--game` だけがリンクに失敗します。
- `--game` のディスクには決まったファイルとゲームだけを入れます（`OUT/root` に残った以前のフルビルドの出力は入れません）。
- 検証: `python -m unittest discover -s foundation/tests/advge`（`GameImageTests` が最小イメージを起動します）。
- 2026-12-12 時点で、`foundation/tests/shell` の `test_exit_restarts_shell` と `test_top_*` の 2 件は、この作業の前の HEAD（0130339）でも失敗していました。
