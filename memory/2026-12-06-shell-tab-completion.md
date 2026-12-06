---
name: shell-tab-completion
description: Foundation シェルの Tab 補完（shell.c の complete()）の仕様と、テストのタイミングの落とし穴
metadata:
  type: project
---

# シェルの Tab 補完

- `foundation/shell/shell.c` の `complete()`（`read_line` の `FND_KEY_TAB`）。語は `;|&<>` と空白で区切る。行頭・`;`・`|`・`&` の直後で `/` を含まない語はコマンド名（組み込み + PATH の `*.wax`／`*.fsh` を拡張子なしで）、他はパス（最後の `/` までを `fnd_dir_open`、なければ `.`）。
- 候補 1 つ: 補って、ディレクトリは `/`、他は空白を足す。複数: 共通接頭辞まで補い、増えなければ候補を下に並べて prompt と行を再描画。
- 引用符・`\`・`$`・`#` を含む語、引用が必要な名前、語が `.` で始まらないときの隠し名は対象外（挿入しても字句解析が変わらないようにするため）。候補は 64 件・2048 bytes。
- 文字挿入は `insert_text()` に共通化した（通常の文字入力も使う）。
- テスト `test_tab_completion`: Tab 後の画面は ready まで遅い（/bin の走査）。Ctrl+C は同じバッチに入れず別バッチで、前のコマンドの描画が終わってから送る（コンソールは到着次第 Ctrl+C を取るため、同じバッチだと Tab 補完前に行を捨てる）。
- 確認: `python -m unittest discover -s foundation/tests/shell -k test_tab`（Windows は `CLANG` と `SRC32_TESTBENCH`）。
