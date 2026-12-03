# bench-script: Lua と PikaPython の速度

CGE のフェーズ 5（`doc/spec_CGE.md` §14.1、#209）の計測です。同じ処理を Lua 5.5 と PikaPython 1.14 で書き、Foundation 上で実行して、1 反復あたりのサイクル数とバイトコード命令数を出します。

```powershell
python examples/bench-script/run.py --lua-source target/lua-work/lua-5.5.1 --newlib-source target/newlib-work/newlib-4.4.0.20231231 --json target/bench-script.json
```

- Lua と Newlib のソースはリポジトリにありません（`tools/lua/README.md`）。Clang と `src32_testbench`（release）が必要です。`CLANG`、`SRC32_TESTBENCH`、`SRC32_LUA_SOURCE`、`SRC32_NEWLIB_SOURCE` も使えます。Windows では `PYTHONIOENCODING=utf-8` を設定します。
- 全体で 30 分前後かかります（Foundation を 4 回起動します）。

## 仕組み

- `kernels.py`: 処理（Lua と Python の対）と期待値。出力が期待値と違うと失敗します。
- `bench.c`: `/bin/bench.wax`。`/bench/list.txt` の順にインタプリタを子プロセスで起動し、出力と所要 tick を `/bench/out.txt` に書きます。`run.py` は実行後のディスクイメージから読みます。
- 時間は、空のスクリプトの時間を引いて反復回数で割ります。`game` は 64 体の生成を除くため、フレーム数の違う 2 回の差を使います。
- 命令数は、反復回数 n と 2n の差です。Lua は `debug.sethook` の count フック、PikaPython は VM の命令ディスパッチにカウンタを足した計測用の `pika.1.wal`（ビルド先だけに作る）で数えます。命令数は CPU モデルに依らないので `--cpu cached` で実行します。

## 注意

- PikaPython の処理は `t[k]` でなく `t.get(k)`／`t.set(k, v)` を使います。計測時は添字が fault したためです（#210、修正済み）。添字に戻すと `array`、`alloc`、`game` の値が変わるので、戻すときは測り直して §14.1 も更新します。
- 反復回数（`ITERATIONS`）は、遅い処理でも数十秒で終わる値にしています。10 ms の tick で測るので、減らすと誤差が増えます。
