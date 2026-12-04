# CGE フェーズ 5: Lua と PikaPython の速度計測 (#209)

- 結果と案は `doc/spec_CGE.md` §14.1、ハーネスは `examples/bench-script/`。言語は未決定で、専用バイトコードは未計測。
- **PikaPython の不具合**: 添字、`len(list)`、`for x in list` が `0x80060001` で fault（#210）。組み込み関数と生成が百万サイクル単位（#211）。どちらも原因は推定だけで未修正。`foundation/tests/pika` はリテラルの表示しか見ないので通る。移植版の機能は、表示だけでなく添字などを実行して確かめる。
- Foundation にはユーザーから読めるサイクルカウンタがなく（`FND_SYSINFO_CPU_PERF` は RTL 用）、スクリプトからの `os.clock()` は pkcl の `times` が `tms` を 0 にするため当てにしない（未実行の推定）。外側のプロセスから `fnd_sys_time_get(0)`（10 ms = 480,000 サイクル）で測る。
- `driver.py --wax3 --import-wal` のコマンドは `--pie` を付けないと、シェルから `bad format (-12)` になる。
- `src32_testbench --cpu pipeline` は Windows のこの機械で 14 frame/秒前後。Foundation を長く動かす計測はバックグラウンドで流し、`--allow-running` を付けて結果ファイルの `DONE` で完了を判定する。
- Lua と Newlib のソースは `target/lua-work/`、`target/newlib-work/` に展開した（git 管理外。`cargo clean` で消える）。
