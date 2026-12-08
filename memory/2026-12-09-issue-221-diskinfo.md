# diskinfo コマンドと fnd_volume_info（Issue #221）

- API 仕様 §11.4 には `fnd_volume_info` が以前から書かれていたが、libfnd には実装も `fnd_volinfo_t` も無かった。`foundation/lib/fnd/volume.c` に追加し、`fnd.h` に 32-byte wire レイアウトの型を置いた。
- `start.c` には足さない。静的リンクする fs はスロットがほぼ一杯で、`start.c` を太らせると `/tmp` の RAM ボリューム用ヒープが消える（`MEMORY.md` の rename の記録と同じ理由）。`volume.c` は WAL と `/usr/sdk` のビルドにだけ入れる。
- 追加 export なので WAL `fnd` は 1.4 → 1.5。更新箇所は `foundation/lib/fnd/fnd.exports`、`foundation/boot/build.py` の `--abi-version`、`foundation/README.md`、`doc/spec_Foundation_API.md`、`CLAUDE.md`。`examples/foundation-sol/build.py` は `fnd.exports` を使う独自 WAL を作るので、source 一覧に `volume.c` を足さないと未定義 export で落ちる。
- `/bin/diskinfo` は `FS_VOLUME_INFO` をパスごとに呼び、`format`（FS2/DSFS/RAM/virtual/network）、`slot`、`flags`（rw/ro）、`total`/`used`/`free` を出す。容量は既定で 1024 進の最大単位（B/KiB/MiB/GiB/TiB/PiB/EiB）に丸め、小数第 1 位まで（`.0` は省略）。`-u` で正確な byte 表示に戻す。仮想ボリューム（`/dev` など）は容量 0 なので `capacity: none`。複数パスはエラーを報告しつつ続行し、最初のエラーを返す。
- 出力は 30 行画面に収まる範囲でテストを分けた。`foundation/tests/shell/test_shell.py` の `test_diskinfo` は FS2 の容量を `fs2.Volume` から、`/tmp` を `fs2.layout(96, 0, 32)` から計算して照合する（`fs/main.c` の `TMP_SECTORS`/`TMP_INODES` と連動）。
- 検証: `CLANG=... python -m unittest discover -s foundation/tests/shell -k diskinfo -v`、`-k test_waxinfo`、`-k programs_import_libfnd`。`examples/foundation-sol/build.py` と `foundation/lib/cc/build.py` のビルドも確認する。
- ランチャーの `test_every_module_is_described` は既存の `keymap` 説明漏れで失敗する（この作業とは無関係）。`test_run_py_forwards_selection` も既存の失敗。