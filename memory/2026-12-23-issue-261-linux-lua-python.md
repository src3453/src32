# CPT32 Linux の Lua と Python (#261)

- 実体は `cpt32-linux-tools/lang/`（`fetch.sh` → `build.sh` → `make-lang-disk.sh` か `boot/add-to-disk.sh IMAGE ~/lang-src32/extra.list`）。Lua 5.5.1 と CPython 3.14.4 を静的リンクする。ソースの変更なしで通る。使い方、ないもの、所要時間は同じ場所の `README.md`。
- CPython のクロスビルドの落とし穴:
  - ホストに同じ 3.14 の Python が要る（`--with-build-python`）。
  - `CCSHARED=` で `-fPIC` を外す。PIC だと `_decimal` や HACL* のハッシュが "branch offset out of range" になる（OpenSSL と同じ）。
  - 64-bit アトミック（`__atomic_load_8` など）は sysroot にない。compiler-rt の `atomic.c` から `libatomic.a` を作る。
  - Lynx 用の OpenSSL は `no-threads` なので `_ssl` がコンパイルできない。スレッドありのものを別に作る。
  - ハッシュのモジュールは HACL* のオブジェクトを共有するので、全部を静的に組み込むとシンボルが重複する。`LIBHACL_*_LIB_SHARED` を `.a` に向ける。
  - `.pyc` は `unchecked-hash` で作る。`mkroot.py` も `debugfs` も更新時刻を保たないため、既定の形式だと毎回コンパイルし直しになる。
- 動作の注意:
  - 3.13 以降の対話モードは読み込みに約 10 秒かかる。`sitecustomize.py` で readline 版を既定にした（`PYTHON_BASIC_REPL=` で戻る）。
  - 深い再帰のトレースバックは、行ごとにソースを解析し直すので数分かかる。ハングではない。
  - musl はどのロケール名も受け入れ、小数点は `.` のまま。Lua 公式テストの `pt_BR` の項目は通らないので飛ばす。
  - 端末のテストでは矢印キーの並びを `TERM` に合わせる。`vt100` は `ESC O D`、`linux` は `ESC [ D`。
- musl のスレッド（`__clone`）は、これで初めて動作を確認した。
- 確認: `SRC32_LINUX_LANG_DISK` を指定して `python -m unittest discover -s lang`（cpt32-linux-tools で実行）。クラスごとに別のマシンを使うので、同時に実行できる。
