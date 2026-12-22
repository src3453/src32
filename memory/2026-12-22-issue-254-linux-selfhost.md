# CPT32 Linux のセルフホスト環境と、Linux 関連の別リポジトリ化

- 利用者の決定（2026-12-22）: Linux 関連のリソースは **GPLv2 の別リポジトリ**にする。`tools/linux` を履歴ごと隣のチェックアウト `../cpt32-linux-tools` に切り出した（`git subtree split`）。あちらは src32 を `SRC32_REPO`（既定は隣の `../src32`）で参照する。
- `src32` の `tools/linux` は削除した。古い `memory/` の `tools/linux/X` は `cpt32-linux-tools/X` と読み替える。切り出しの後に `main` へ入った ext4 化（#255）は `git am -3` で移した。**切り出した元を消す前に、切り出し後のコミットがないか `git log -- <path>` で確かめる。**
- 削除前に作った WSL の生成物（`~/busybox-demo`、`~/busybox-x11` などの `rootfs.list`、`~/xsrc32/build` の `config.status`）は `src32/tools/linux` を絶対パスで指すので、使う前に `cpt32-linux-tools` のスクリプトで作り直す。
- 隣の `../cpt32-linux` はそれではなく、カーネルツリー（WSL の `~/linux-src32`）の途中で止まったクローン。
- 構成: clang／lld／llvm-ar などを 1 つの静的バイナリ `/usr/bin/llvm`（約 100 MB、オンデマンドで読む）にし、GNU make と `/usr` の sysroot と一緒に ext4 のディスクへ入れる。手順とテストは `cpt32-linux-tools/selfhost/README.md`。
- LLVM（WSL の `~/llvm-src32`、ブランチ `src32`）の変更:
  - `RuntimeLibcalls.td` に SRC32 の定義がなく、`fmax`、`ldexp`、8 byte アトミックなどでバックエンドが落ちていた。`SRC32SystemLibrary` を足した。64-bit のシフトと乗算だけは `Unsupported` にしてインライン展開を保つ（カーネルに `__ashldi3` などがないため）。
  - `src32-unknown-linux-musl` をドライバが扱う。`__linux__`、`elf32src32`、既定 CPU は `cpt32`、PIE なし。
- 落とし穴:
  - clang の設定ファイルは呼び出し名で選ばれる。`clang.cfg` は `clang++` では読まれない。トリプル名の `.cfg` なら両方で読まれる。
  - `-static` のない実行ファイルは PT_INTERP を持ち、動的ローダがないので「not found」で起動に失敗する。
  - libc++abi を CMake の `STATIC_LIBRARY` の try-compile で作ると、ない関数も「ある」と判定される。`LIBCXXABI_HAS_CXA_THREAD_ATEXIT_IMPL=OFF` が要る。LLVM は `std::random_device` を使う。
  - sysroot のヘッダや toolchain ファイルの更新時刻が変わると、LLVM が全部コンパイルし直しになる（4 並列で約 55 分）。
- 検証: `selfhost/test_selfhost.py`（cached-relaxed、RAM 128 MiB、約 7 分）。ゲストの clang が作るオブジェクトはホストのクロスコンパイラとバイト単位で一致した。バックエンドは `tools/llvm-target` の 46 件。
- 未確認: ゲスト内での musl・BusyBox・カーネル・LLVM のビルド、他の CPU 方式、128 MiB 未満、スレッド。
