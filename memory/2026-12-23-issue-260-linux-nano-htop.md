# CPT32 Linux の htop と GNU nano (#260)

- 実体は `cpt32-linux-tools/apps/`（`fetch.sh` → `build.sh` → `make-apps-disk.sh` か `boot/add-to-disk.sh IMAGE ~/apps-src32/extra.list`）。ncurses は `lynx/build.sh ncurses` のものを使う。どちらもソースの変更なしで通る。
- 既存ディスクへの追加は `lynx/add-to-disk.sh` を `boot/add-to-disk.sh IMAGE LIST` に一般化した。移植を増やすときは `extra.list` を作ればこれを使える。
- 落とし穴:
  - curses は変わった文字だけを送る。シリアルの出力を待つテストで画面上の文字列をそのまま期待すると、一部が前の画面と同じときに一致しない（htop のフィルタ欄の `sleep 4321` は 1 文字ずつ届く）。固定の表示を待つか、`/dev/vcs` で画面全体を読む。
  - テストで全画面プログラムが残ると、同じマシンを使う後続のテストもすべて待ち時間切れになる。失敗したら `-k` で 1 件ずつ実行して切り分ける。
  - カーネルに `CONFIG_TASKSTATS` がないので、htop の I/O タブに数値は出ない。
- 確認: `SRC32_LINUX_APPS_DISK` を指定して `python -m unittest discover -s apps`（cpt32-linux-tools で実行、約 1 分）。
