# Foundation のディスク I/O と起動の性能

- 原因はシステムコールの出入りではなくディスク経路だった。Cached で `time_get` は約574 cycle、レジスタ退避・復帰は約60 cycle。起動からコマンド実行までのゲスト命令は全 cycle の1割未満で、残りは HALT。
- IDC はコマンドごとに HDD で10 msの遅延がかかり、コマンド中はエミュレータが毎 cycle デバイスを進めるのでホスト時間も増える。まず IDC コマンドの数と量を減らす。
- WAX v3: Foundation は起動のたびにファイル全体を読む。llvm-src32 はゼロ初期化の書換可能な大域変数を末尾に並べ、`memory_size > file_size` で出力する（`trim_zero_tails`）。再配置語は値が0でもファイルに残す。以前は `uxn.wax` 1.3 MB の93%がゼロだった。
- disk サービス: 書込成功後は重なる窓を更新する（捨てると、metadata を書くたびに64 KiBを読み直す）。失敗後は全窓を捨てる。`disk_cache_write` は書込の**後**に呼ぶ。
- FS2: 連続 sector は `sec_write_run`（`v->out`、最大8）で1コマンドにする。順序の契約は spec_FS2 §9.1。DIRTY の設定と解除は操作ごとのままで、残る単一 sector 書込の多くはこれと inode、末尾の連結。
- 測定（HDD モデル、bench_disk）: 64 KiB 書込 5.7→1.45 s、`uxn` 起動 1.32→0.17〜0.22 s、IDC read 382→48 回、ベンチ全体のホスト時間 約64〜81→23 s。
- 再測定: `foundation/tests/perf/bench_disk.c` を WAX v3（`--import-wal .../fnd.1.wal`）でビルドし、`build.py --bin-dir` で image に入れて、`--stop-ticks 6000`、testbench `--frames 3000 --type '120=bench_disk\n'` で実行する。
- 残る改善候補: DIRTY 解除の遅延（耐久性の契約が変わる）、テストの並列実行（シェルテストは1件ごとに固定660フレーム）。disk キャッシュ窓の増量と追記の末尾 block の二重書込は 2026-12-04 に対処（`memory/2026-12-04-foundation-disk-commands.md`）。
- 既存の失敗: `foundation/tests/fs` の `test_root_listing_reserved_names_once`（期待値に `/dev/input` がない）。
- シェルテスト33件の所要時間は、テストごとの計測を付けた回で358→294秒（全件が短縮）。付けない回は353→369秒で、ばらつきがある。前後比較は `--durations 0` を付けて同条件で繰り返す。
- Windows の Git Bash から `tools/solc/test_sol_foundation.py` を実行すると `WinError 6`（標準入力ハンドル）で3件失敗することがある。PowerShell では27件通過する。`foundation/tests/wax` と `fs` のホストテストは `CC` に MinGW gcc（wax は `-fPIC`）を指定する。
