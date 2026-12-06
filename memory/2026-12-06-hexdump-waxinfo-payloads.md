# hexdump と waxinfo -D／-x

- `/bin/hexdump`（`foundation/bin/hexdump.c`）は編集しない 16 進ダンプ。`hex` は TUI エディタで 64 KiB 上限・リダイレクト不可なので別コマンド。書式（`hexdump_core.h` の `hd_dump`）はアドレス 8 桁、8 byte ごとに空白を足した 16 byte、`|text|`。最終行は終端アドレスだけ。
- `waxinfo -D`／`-x` は `disasm_core.h`／`hexdump_core.h` を include し、`dis_puts`／`hd_puts` を waxinfo の `out` へつなぐ。各ヘッダの `*_puts` は includer が定義する契約。
- waxinfo は元々 payload を読まない設計。`-D`／`-x` だけ例外で、ブロック／セグメントを 1 つずつ `fetch` する（2 MiB 超は表示しない、圧縮セグメントは `compressed: not shown`）。`-a` は構造のみで `-D`／`-x` を含めない。`-D` か `-x` だけだと構造表示は既定の `-hld` にならず payload のみ。
- v4 のセグメントにアドレスはなく、位置は 0 起点。v2／v3 はロード先アドレスを使う。
- `waxinfo -x` は有効なオプションになったので、usage テストの不正オプションは `-z` に変えた。
- 確認: `python -m unittest discover -s foundation/tests/shell -k hexdump` と `-k test_waxinfo`（Clang と `src32_testbench` が必要。Windows では `CLANG` と `SRC32_TESTBENCH` を指定）。
