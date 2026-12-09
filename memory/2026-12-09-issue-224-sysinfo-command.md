# /bin/sysinfo（Fastfetch 風のシステム概要）

Issue #224。Foundation の標準コマンドとして `foundation/bin/sysinfo.c` を追加した。

## 契約
- 1 項目 1 行。OS とカーネル ABI、ホスト（`CPT32 (SRC32)`）、起動からの時間、プロセス数、Main RAM の使用量と容量、VRAM、PCMRAM、`/` の形式・空き容量・slot・`rw`/`ro`、表示サイズとフォント、キーボード配列（`doc/spec_Foundation_shell.md` §10.3）。
- 取得に失敗した項目は `n/a (<message>)` にして残りを続ける。`sys_info` sel 0 の失敗だけは `cmd_report` で終了する。
- 容量は `diskinfo` と同じ 1024 進・小数第 1 位（`.0` は省く）。境界の 1024 は次の単位へ繰り上げる。
- ロゴと色は STDOUT がコンソールで、幅が `LOGO_WIDTH + 2 + INFO_WIDTH`（= 66）以上のときだけ。`NO_COLOR` があれば色を付けない。

## 落とし穴
- **ハンドル値でリダイレクトを判定できない**。`build_startup` は渡した handles 配列の位置で role を振るので、子では常に stdin=1、stdout=2、stderr=3、fs=4、console=5 になる。`fnd_std_out() == fnd_console()` は常に偽。`fnd_stream_stat(fnd_std_out(), &st)` の `st.type == FND_TYPE_CONSOLE` で判定する（API 仕様 §8.3 の記述どおり）。console サービスも pty も `FND_TYPE_CONSOLE` を返す。
- 新しいコマンドは `build.py` の `COMMANDS` と `launcher.DESCRIPTIONS` の両方に足す。後者を忘れると `test_every_module_is_described` が落ちる（既知の `keymap` 欠落とは別）。
- PCG は 30 行。テストはバナー 2 行 + プロンプト + 11 行 + プロンプトで収まる。40 桁にするとロゴは消えるが、`mode 40` 自体が画面を消すのでその行は期待値に含めない。
- テストの空きメモリはイメージとタイミングで変わる。`Memory:` の使用量と `Uptime:` の値は正規化し、ディスクの容量は `fs2.Volume` と `free_blocks()` から計算する。

## 検証
```sh
CLANG=".../clang.exe" SRC32_TESTBENCH=".../src32_testbench.exe" \
  python -m unittest discover -s foundation/tests/shell -k test_sysinfo -v
```
`foundation/tests/launcher` には既存の失敗（`keymap` の説明欠落、`--commands` 転送）がある。
