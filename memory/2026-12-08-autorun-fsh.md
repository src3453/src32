# /etc/autorun.fsh（暫定のコマンド列スクリプト）

- 旧 `/etc/autorun`（1 行目のプログラムだけ）は廃止し、`/etc/autorun.fsh` に置き換えた。init は最初の対話シェルの前に `/bin/shell.wax /etc/autorun.fsh` を 1 回だけ起動して待つ。
- シェルは引数があるとスクリプトモード（`run_script`）になり、バナーを出さず、1 行 1 コマンドを `run_line` で実行して終了する（終了コードは `exit` の値か最後の `$?`）。fsh の仕様（変数・引数・入れ子・コメント）は未定なので、今は対話入力と同じ規則を行ごとに適用するだけ。
- 絶対パスの行（`/games/x/game.wax`）は PATH 解決を通らず直接実行されるので、`cge_editor`（`src/cge/game.rs`）は `etc/autorun.fsh` にその 1 行を書く。
- コマンド名としての `foo.fsh` の実行（`spawn_program`）は引き続き `FND_E_UNSUPPORTED`。fsh 仕様が決まったらスクリプトモードと一緒に置き換える（横に別実装を足さない）。
- 検証: `SRC32_TESTBENCH=target/release/src32_testbench.exe python -m unittest foundation.tests.disk.test_disk_boot -k autorun`（約 100 秒）。
