# WAX/WAL v4 — セグメント独立配置の実行形式とライブラリ

Revision 4.0、2026-12-05。Status: **実装済み**。ツール（`tools/wax/wax4.py`）、コンパイラ（`tools/llvm-src32` の `--wax4`／`--wal4`）、Foundation のカーネルローダ（`foundation/kernel/wax4.inc`、codec 0〜2）、libfnd が対応し、Foundation のサービス・コマンド・WAL は v4 でビルドします（§15）。

「〜しなければならない (MUST)」「〜してはならない (MUST NOT)」「〜してよい (MAY)」は規範的な要求を表します。多バイト整数は、明記しない限り big-endian の符号なしです。範囲は半開区間です。すべての計算（`count * entry_size` を含む）は、u32 の wrap なしで検査しなければなりません。

[v2](spec_WAX.md) と [v3](spec_WAX_v3.md) の形式と動作は変わりません。v4 は同じ magic で `version = 4` を使い、v2／v3 のローダは拒否しなければなりません。v3 の版番号を書き換えても v4 にはなりません。

## 1. 目的と v3 からの変更

| v3 の制約 | v4 |
|---|---|
| WAL の静的データにアドレスを置けない | DATA の再配置（§8） |
| モジュールごとに RX と RW が交互に並び、保護領域が足りなくなる | TEXT と DATA を別々に配置し、全体で 3 領域（§10） |
| C の関数ポインタがモジュールを越えられない | 関数ポインタは関数記述子のアドレス（call ABI 2、§11） |
| signature に `float`、8/16-bit、可変長がない | 型を追加（§11.4） |
| ヘッダの空きが少なく、項目を足すには版を上げる | セクション表と、無視してよいセクション（§3） |
| 自動の初期化・終了処理がない | INIT／FINI（§9） |
| 記号が 1 つでもないと起動できない | weak import（§7） |
| ファイルを圧縮できない | TEXT／DATA の任意の conde 圧縮（§5.1） |

WAX は固定アドレスの `user_stack_top`／`base_addr` を持たず、**すべての v4 画像は位置独立**です。コードには絶対アドレスがないので、v3 の `LDIH`／`LDIL` の再配置（kind 1）はありません。

v3 と同じく、次は定めません：遅延束縛、記号の interposition、TLS、COMDAT、構造体の値渡し、実行時のロード・アンロード（`dlopen`）、プロセス間のコード共有、任意（なくてもよい）依存、署名。

## 2. 範囲と識別子

- WAX は user mode の実行ファイル、WAL は user mode のライブラリです。どちらも常に Extension P の保護の下で動きます。supervisor モジュールは定めません。
- ライブラリの識別子は `(image_id, abi_major)` です。`abi_minor >= min_minor` が依存を満たします。minor の改訂は旧 ABI とその意味を保たなければなりません。
- コンテナ版、call ABI（`call_abi`）、ライブラリの ABI 版、OS の syscall ABI（`os_id`、`os_major`、`os_min_minor`）は別々の識別子です。対応していない値は拒否しなければなりません。
- v4 の `call_abi` は 2 です。1 つの依存グラフに call ABI 1 と 2 を混ぜてはなりません。

## 3. ヘッダとセクション表

### 3.1 ヘッダ（32 bytes）

| Offset | Size | 内容 |
|---:|---:|---|
| 0 | 4 | magic `57 41 58 00` |
| 4 | 2 | version = 4 |
| 6 | 2 | type：1 WAX、2 WAL |
| 8 | 2 | arch = 1（SRC32） |
| 10 | 2 | flags = 0 |
| 12 | 4 | header_size = 32 |
| 16 | 4 | file_size = 実際のファイル長 |
| 20 | 4 | call_abi = 2 |
| 24 | 4 | section_count |
| 28 | 4 | section_table_offset |

### 3.2 セクション表の項目（24 bytes）

| 語 | 名前 | 内容 |
|---:|---|---|
| 0 | type | §3.3 |
| 1 | flags | bit 0 `REQUIRED`。他は 0 |
| 2 | offset | ファイル先頭からの位置。4 の倍数 |
| 3 | size | byte 数。0 は不可 |
| 4 | entry_size | 1 項目の byte 数。byte 列のセクションは 1 |
| 5 | count | 項目数。`count * entry_size == size` |

項目は type の昇順で、同じ type は 1 つまでです。空の表はセクションそのものを省きます。ヘッダ、セクション表、各セクション、各セグメントの payload は互いに重ならず、`file_size` の中になければなりません。開始位置はすべて 4 の倍数で、隙間は 0 です。ヘッダより後の並び順は自由です。

### 3.3 セクションの種類

| type | 名前 | entry_size | REQUIRED | 必須 |
|---:|---|---:|:---:|:---:|
| 1 | INFO | 48 | 1 | ○ |
| 2 | STRINGS | 1 | 1 | ○ |
| 3 | SEGMENTS | 32 | 1 | ○ |
| 4 | DEPENDS | 16 | 1 | |
| 5 | EXPORTS | 24 | 1 | WAL のみ、○ |
| 6 | IMPORTS | 24 | 1 | |
| 7 | RELOCS | 8 | 1 | |
| 8 | INIT | 4 | 1 | |
| 9 | FINI | 4 | 1 | |
| 10 | METADATA | 1 | 0 | |
| 11 | DEBUG | 1 | 0 | |

- ローダは、知らない type に `REQUIRED` があれば UNSUPPORTED で拒否しなければならず、なければ中身を解釈せずに無視しなければなりません（範囲と重なりの検査は行います）。
- 上の表の type は、`REQUIRED` と entry_size が表のとおりでなければなりません。
- type `0x80000000` 以上はベンダー用です。
- 以後の拡張は、新しい type の追加で行います。既存の項目の長さは変えません。無視されると正しく動かない拡張には、`REQUIRED` を付けなければなりません。

## 4. INFO と STRINGS

INFO は 12 語です。

| 語 | 名前 | 内容 |
|---:|---|---|
| 0 | image_id | 文字列オフセット |
| 1 | abi_major | 0 以外 |
| 2 | abi_minor | |
| 3 | os_id | 文字列オフセット |
| 4 | os_major | 0 以外 |
| 5 | os_min_minor | |
| 6 | entry | WAX：TEXT 内のオフセット。WAL：0 |
| 7 | stack_size | WAX：0 でない 8 の倍数。WAL：0 |
| 8 | heap_hint | WAX：求めるヒープの byte 数（8 の倍数）。0 は指定なし。WAL：0 |
| 9–11 | reserved | 0 |

STRINGS と、ID・記号名の文法は [v3 §2.1](spec_WAX_v3.md#21-strings) と同じです。

## 5. SEGMENTS

項目は 8 語です。

| 語 | 名前 | 内容 |
|---:|---|---|
| 0 | kind | 1 TEXT（RX）、2 DATA（RW） |
| 1 | alignment | 4 以上 4096 以下の 2 のべき |
| 2 | file_offset | payload の位置。raw_size が 0 なら 0 |
| 3 | stored_size | ファイル上の byte 数 |
| 4 | raw_size | 展開後の初期化済み byte 数 |
| 5 | memory_size | 確保する byte 数。0 以外、`>= raw_size` |
| 6 | codec | §5.1 |
| 7 | reserved | 0 |

- TEXT はちょうど 1 つ、DATA は 0 か 1 つで、この順に並べます。
- TEXT の `memory_size` は 4 の倍数です。TEXT にはコードと、**アドレスを含まない**定数を置きます。
- DATA には書き換え可能なデータ、ゼロ初期化領域、アドレスを含む定数（vtable、文字列ポインタ表など）、関数記述子を置きます。
- ローダは `raw_size` byte を書き、`memory_size` までをゼロにします。
- `entry` は 4 の倍数で、先頭の 1 命令全体が TEXT の `raw_size` 内になければなりません。
- 書込みと実行の両方を許す領域は作れません。

### 5.1 圧縮（任意）

| codec | 形式 | stored の中身 |
|---:|---|---|
| 0 | 非圧縮 | そのまま。`stored_size == raw_size` |
| 1 | conde rle | `cpt_rle_compress` の出力（PackBits） |
| 2 | conde lzma | `cpt_lzma_compress` の出力（LZMA-Alone ストリーム） |

API の規約は `foundation/include/foundation/conde.h` です。

- 圧縮は**作る側の任意**で、ツールの既定は codec 0 にします。圧縮して小さくならない場合は、codec 0 にしなければなりません（codec が 0 以外なら `0 < stored_size < raw_size`）。
- ローダは codec 0 を必ず扱います。1 と 2 は実装してよい機能で、扱えない codec は UNSUPPORTED で拒否します。知らない codec も同じです。
- 展開結果はちょうど `raw_size` byte で、入力はちょうど使い切らなければなりません。違反は FORMAT です。出力容量には `raw_size` を渡し、超えて書いてはなりません。
- codec 2 の辞書は 64 KiB 以下とします。ヘッダの展開後サイズは `raw_size` と一致し、`lc + lp <= 4` でなければなりません。codec 2 を扱うローダは、128 KiB の作業領域（辞書 64 KiB と確率表）を用意します。用意できない場合は UNSUPPORTED です。
- 圧縮するのはセグメントの payload だけです。表、文字列、METADATA、DEBUG は圧縮しません。
- ローダは展開の前に、`raw_size` と `memory_size` へ資源の上限を適用しなければなりません。

## 6. DEPENDS と EXPORTS

### 6.1 DEPENDS（16 bytes）

`library_id`、`abi_major`、`min_minor`、`reserved = 0`。依存の解決は [v3 §4.1](spec_WAX_v3.md#41-dependency-entry-16-bytes) と同じで、次を加えます。

- 提供者の候補は、`version = 4` かつ `call_abi = 2` の WAL だけです。ほかの版の同じ ID のファイルは候補にしません。候補がなくて ABI の合わないファイルだけがある場合は ABI_MISMATCH です。
- すべての依存は、1 つ以上の import で使わなければなりません（weak import でもかまいません）。

### 6.2 EXPORTS（24 bytes、WAL のみ）

| 語 | 名前 | FUNCTION（kind 1） | OBJECT（kind 2） |
|---:|---|---|---|
| 0 | name | 記号名 | 記号名 |
| 1 | kind | 1 | 2 |
| 2 | segment | 2（DATA） | 1 または 2 |
| 3 | value | 関数記述子の DATA 内オフセット | セグメント内オフセット |
| 4 | size | 8 | 0 以外 |
| 5 | signature | 必須（§11.4） | 0 |

項目は名前の ASCII 順で、重複は kind が違っても認めません。FUNCTION の `value` は 4 の倍数で、正しい関数記述子（§11.2）を指さなければなりません。OBJECT の範囲は、指定したセグメントの `memory_size` に収まらなければなりません。

## 7. IMPORTS

項目は 24 bytes です。

| 語 | 名前 | 内容 |
|---:|---|---|
| 0 | dependency_index | DEPENDS の番号 |
| 1 | name | 記号名 |
| 2 | kind | 1 FUNCTION、2 OBJECT |
| 3 | size | FUNCTION：0。OBJECT：export と同じ大きさ |
| 4 | signature | FUNCTION：export と byte 単位で同じ。OBJECT：0 |
| 5 | flags | bit 0 `WEAK`。他は 0 |

import には固定のスロットがありません。解決した値は、RELOCS の IMPORT 再配置が指す DATA の語に書きます。値は、FUNCTION なら**提供者の関数記述子のアドレス**、OBJECT ならオブジェクトのアドレスです。各 import は 1 つ以上の再配置で使わなければならず、`(dependency_index, name)` は重複できません。

- 記号は、指定した依存の export だけから名前と kind で探します。推移的な依存の export は見えません。
- **weak import**：提供者に名前がなければ、その import の再配置先すべてに 0 を書き、起動を続けます（addend は無視）。名前があるのに kind、signature、大きさが違う場合は、weak でも SYMBOL_MISMATCH です。weak でない import に名前がなければ SYMBOL_MISSING です。
- weak は記号だけに効きます。依存するライブラリ自体がない場合や、`min_minor` を満たさない場合は起動できません。新しい記号を任意で使うプログラムは、`min_minor` をその記号がない版のままにします。
- プログラムは weak な記号を使う前に、アドレスが 0 でないことを確かめなければなりません。

## 8. RELOCS

項目は 8 bytes（2 語）です。再配置する語は常に DATA にあります。

| 語 | 内容 |
|---:|---|
| 0 | offset：DATA 内のオフセット。4 の倍数で、語全体が `memory_size` 内 |
| 1 | bit 0–7 kind、bit 8–31 import 番号（kind 3 以外は 0） |

| kind | 名前 | 書く値（`A` は読み込み直後のその語。addend） |
|---:|---|---|
| 1 | TEXT | このモジュールの TEXT の配置先 `+ A` |
| 2 | DATA | このモジュールの DATA の配置先 `+ A` |
| 3 | IMPORT | 解決した import の値 `+ A` |

- 項目は offset の狭義昇順です。ほかの kind は拒否します。
- 加算は mod 2^32 です。kind 1 の `A` は TEXT の、kind 2 の `A` は DATA の `memory_size` 以下でなければなりません。
- FUNCTION の import では `A = 0` でなければなりません。
- TEXT は再配置しません。そのため、同じ画像の TEXT はどの配置でも同じ内容です。
- ゼロ初期化の部分にある語は `A = 0` です。
- ローダは、ユーザーコードを実行する前にすべての再配置を終えます。DATA は書き換え可能なままで、束縛はプロセス内の保護境界ではありません。

## 9. INIT と FINI

INIT と FINI の項目は、DATA 内の関数記述子のオフセット（u32）です。記述子の指す関数の型は `fn()->void` です。どちらも、表の順がそのモジュール内の呼出し順です。WAX と WAL の両方が持てます。

ローダはユーザーコードを呼びません。代わりに、次の**起動情報**を user mode から読めるメモリ（DATA の領域内、ヒープより下）に置き、そのアドレスを入口の R1 に渡します。INIT／FINI がなくても置きます。

| 語 | 内容 |
|---:|---|
| 0 | この構造体の byte 数 = 20（将来は後ろに追加） |
| 1 | init_count |
| 2 | init：関数ポインタ（記述子のアドレス）の配列 |
| 3 | fini_count |
| 4 | fini：同上 |

- `init` は依存の後順（依存されるライブラリが先、WAX が最後）で、モジュール内は表の順です。
- `fini` はモジュールの順を逆にします（WAX が先）。モジュール内は表の順です。
- WAX のランタイムは、`main` の前に `init` を順に呼びます。正常終了（`main` からの戻りと `exit`）では、`atexit` の処理の後に `fini` を順に呼びます。
- fault、他からの強制終了、syscall の直接の終了では、`fini` は呼ばれません。
- 初期化関数の中で終了した場合の `fini` の扱いは未定義です。

`main` から戻った場合は、起動コードが `fini` を呼んでから終了を要求します。`exit` の経路はランタイムが担当します。Foundation では、起動コードが `init` を呼ぶ前に `fnd_runtime_start(起動情報)` を呼び、libfnd の `fnd_exit` が `fini` を呼びます（libfnd 1.4。静的リンクでも、WAL `fnd` の import でも同じです）。`fnd_runtime_start` を持たないランタイムでは、`fini` が呼ばれるのは `main` から戻った場合だけです。`fini` の中で `exit` した場合の扱いは未定義です。

## 10. 配置と保護領域

ローダは各画像の TEXT と DATA を、別々の任意の位置に（alignment を守って）置きます。v4 のグラフは、起動時に次の **3 領域**だけを使うように配置しなければなりません。

| region | 内容 | 権限 |
|---:|---|---|
| 0 | WAX のスタック（`stack_size` byte、起動前にゼロ） | RW |
| 1 | すべての TEXT を連続して詰めた範囲 | RX |
| 2 | すべての DATA と起動情報を連続して詰めた範囲 | RW |

- 範囲の中の整列用の隙間は、そのプロセスが所有するゼロ埋め済みのメモリでなければなりません。
- ヒープを後ろに伸ばせるように、DATA の範囲の上に空きを置き、領域 2 を伸ばします。
- 残りの領域は OS が使えます（MMIO の付与、離れたヒープなど）。
- ページ単位で権限を付ける実装（Extension V）では、TEXT の範囲と DATA の範囲を別々の 4 KiB ページから始めます。モジュールごとのページ境界は要りません。
- 範囲は実在する user 用の RAM の中で、OS や他のプロセスのメモリと重なってはなりません。デバイス、VRAM、ROM、CPU 予約領域はファイルから要求できません。

したがって、ライブラリの数は領域の上限（REGION_LIMIT）に影響しません。

## 11. Call ABI 2

### 11.1 レジスタと呼出し

スタック引数、R28 = SP（呼出境界で 8 byte 整列）、R29 = FP、R1..R27 と R31 が caller-saved であること、戻り方（Normal mode で `JR R31`）は [call ABI 1](spec_WAX_v3.md#6-public-call-abi-1-src32-module-stack-abi) と同じです。違いは次のとおりです。

- **R30 は現在のモジュールの DATA の配置先**です。コードの位置は表しません。callee は呼出し元のために R30 を保存します。DATA を持たないモジュールの R30 の値は定めません。
- DATA へは R30 + オフセットでアクセスします。
- TEXT 内のアドレス（定数、遠い分岐や呼出し）は PC 相対で作ります。`JAL` にオフセット 0 を指定すると、R31 に次の命令のアドレスが入ります。戻り番地を保存してから使います。
- コードに絶対アドレスを埋め込んではなりません。
- モジュール内の直接呼出しは R30 を変えません。`JAL` の届く範囲（16-bit オフセット）を超える場合は、PC 相対で求めて `JALR` します。

### 11.2 関数記述子と関数ポインタ

関数記述子は DATA に置く 8 bytes（4 byte 整列）です。

```
desc + 0: コードのアドレス（TEXT 再配置）
desc + 4: そのモジュールの DATA の配置先（DATA 再配置、A = 0）
```

ファイル内の記述子は、`desc` に kind 1（`A` は TEXT 内の 4 の倍数で、初期化済みの命令を指す）、`desc + 4` に kind 2（`A = 0`）の再配置がなければなりません。EXPORTS、INIT、FINI が指す記述子を、ローダはこの条件で検査します。

**関数ポインタは、記述子のアドレス 1 語です。** null は 0 です。C／C++ の関数ポインタは、そのままモジュールを越えて渡せます。

- 関数ポインタ経由の呼出しは、同じモジュールの関数でも次の手順にします：記述子の 2 語を scratch レジスタに読む → R30 を保存 → R30 = 語 1 → `JALR` 語 0 → R30 を戻す。
- import した関数の直接呼出しは、DATA の語（IMPORT 再配置先）から記述子のアドレスを読み、同じ手順にします。
- **記述子は定義側のモジュールが 1 つだけ持ちます。** export する関数と、アドレスを取る関数に置きます。他のモジュールは IMPORT 再配置でそのアドレスを得るので、同じ関数のポインタは比較すると等しくなります。

### 11.3 入口とスレッド

WAX の入口は `fn(ptr)->void` で、Normal mode、USP = スタックの上端、UFP = 0、UGP = WAX の DATA の配置先、R1 = 起動情報（§9）、R2..R27 = 0、R31 = 0 で始まります。入口は戻ってはならず、OS の ABI で終了を要求します。

OS がコードのアドレスを直接受け取るサービス（Foundation の `thread_create` など）には、関数ポインタを渡せません。ランタイムは中継関数を用意します。中継関数のコードアドレス（記述子の語 0）を OS に渡し、本来の関数ポインタと引数はメモリで渡します。中継関数は記述子から R30 を設定するので、OS が与える R30 に依存しません。そのため、syscall ABI の変更は要りません。

Foundation では `foundation/include/foundation/sys.h` の `fnd_sys_thread_create` がこの中継を行います。渡した `sp` の位置の 8 bytes に `{entry, arg}` を置き、その下の 8 bytes を中継関数の引数領域にします（呼出し側のスタックは `sp` の上下に 8 bytes の余裕が必要です）。

コールバックを受け取るライブラリは、受け取ったポインタを上の手順で呼びます。ポインタの寿命と型の正しさは、API の契約です。

### 11.4 Signature

```
signature := "fn(" [ type { "," type } [ ",..." ] ] ")->" result
type      := i8 | u8 | i16 | u16 | i32 | u32 | i64 | u64 | f32 | f64 | ptr | fnptr
result    := type | "void"
```

空白は入れません。`...` は、名前付き引数が 1 つ以上ある場合に、末尾にだけ書けます。

| 型 | 引数（スタック） | 戻り値 |
|---|---|---|
| `i8`、`i16` | 呼出し側が 32-bit に符号拡張した 1 語 | R1（callee が符号拡張） |
| `u8`、`u16` | 呼出し側が 32-bit にゼロ拡張した 1 語 | R1（callee がゼロ拡張） |
| `i32`、`u32`、`ptr`、`fnptr` | 1 語 | R1 |
| `f32` | IEEE-754 binary32 のビット列 1 語 | R1 |
| `i64`、`u64`、`f64` | 上位語、下位語の順。4 byte 整列 | R1 = 下位、R2 = 上位 |

- 引数領域全体は 8 byte に切り上げ、呼出し側が解放します。
- **可変長引数**：名前付き引数の後に、可変部の各引数を型の整列（最大 8）に揃えて置きます。`va_start` は最初の可変引数の位置を指します。型の昇格は C の規則に従います（`float` は `double`）。
- `fnptr` は call ABI 1 の 2 語ではなく、1 語です。
- 構造体の値渡しはできません。明示的なポインタを使い、レイアウトはライブラリが文書化します。
- 一致の判定は byte 単位です。符号の区別は LLVM IR に残らないので、export 一覧の記述が正です。signature は機械レベルの型だけを表し、所有権や安全性は表しません。

## 12. METADATA と DEBUG

どちらも NOLOAD で、プロセスのメモリには置きません。

METADATA は、次のレコードを詰めて並べた byte 列です。

```
u32 key_length
u32 value_length
key   (ASCII、NUL なし。0 を足して 4 の倍数にする)
value (0 を足して 4 の倍数にする)
```

| key | value |
|---|---|
| `app.name` | UTF-8 の表示名 |
| `app.version` | UTF-8 の版文字列 |
| `app.icon` | 予約（画像形式は別途定める） |

- key の文法は image_id と同じです。知らない key は無視します。
- **METADATA は権限を与えません。** デバイスや MMIO の権限は、OS の仕組みで決めます。起動の可否を左右する項目は、METADATA ではなく `REQUIRED` のセクションにします。
- METADATA が壊れていても、ローダは起動を拒否しなくてかまいません。読むツールは範囲を検査しなければなりません。

DEBUG は不透明な byte 列です。

## 13. 起動の手順

1. すべての画像の構造、セクション、文字列、記号、signature の文法、再配置の範囲、記述子を検査します。後でファイルが変わっても影響しないように、検査した byte を固定します。確保の前に資源の上限を適用します。
2. 依存を解決します（循環と版の衝突は拒否）。
3. すべての import を照合します。
4. スタック、TEXT の範囲、DATA の範囲を予約し、§10 の配置を決めます。
5. S mode で、セグメントを読み込み（必要なら展開し）、残りとスタックをゼロにし、再配置を適用し、起動情報を書きます。ここではライブラリのコードを実行しません。addend と関数記述子の中身は（圧縮された）セグメントの中にあるので、この段階で検査し、違反は FORMAT にします。この段階の失敗でも、予約はすべて解放します。
6. 領域とレジスタを設定して user mode に入ります（[v3 §7](spec_WAX_v3.md#7-atomic-os-launch-contract) の手順 4）。

失敗した場合は予約をすべて解放し、部分的に起動したプロセスを残してはなりません。終了時の扱いと、再利用するメモリをゼロにする規則は v3 と同じです。

エラーの分類は v3 と同じです：FORMAT、UNSUPPORTED、DEPENDENCY_MISSING、ABI_MISMATCH、DEPENDENCY_CONFLICT、DEPENDENCY_CYCLE、SYMBOL_MISSING、SYMBOL_MISMATCH、ADDRESS_CONFLICT、REGION_LIMIT、RESOURCE_LIMIT。

Foundation のローダの資源の上限は次のとおりです（超過は RESOURCE_LIMIT）。

| 項目 | 上限 |
|---|---:|
| 画像（WAX と WAL の合計） | 8 |
| セクション | 24 |
| 1 画像の依存 | 8 |
| 1 画像の export | 4096 |
| 1 画像の import | 2048 |
| 1 画像の再配置 | 65536 |
| 1 画像の INIT、FINI | 各 256 |
| 1 セグメントの `memory_size` | 256 MiB |

実際に使える大きさは、プロセスに割り当てられる RAM でさらに制限されます。

## 14. 受け入れ条件

- 依存のない WAX、WAL を import する WAL、DATA のない画像、`raw_size = 0` の DATA を受け付ける。
- WAL の静的なポインタ（`static int *p = &x;`、文字列表、vtable、import した記号のアドレス）が、2 つの異なる配置で正しい。
- データを持つ WAL を 5 個以上使うグラフが、3 領域で起動する。
- モジュールを越えるコールバック、入れ子の呼出し、R30 の復元、関数ポインタの等値比較、新しいスレッドでの関数呼出し。
- §11.4 のすべての型の引数と戻り値、可変長の呼出し。
- INIT／FINI の順序。fault では FINI を呼ばない。
- weak import：記号があれば束縛し、なければ 0。型の違いは拒否。
- 知らない任意セクションは無視し、知らない `REQUIRED` セクションは拒否する。
- codec 1、2 の往復。途中で切れた入力、余った入力、`raw_size` より長い・短い出力、64 KiB を超える辞書、知らない codec を拒否する。
- 表と payload の重なり、オフセットや件数のオーバーフロー、TEXT 内や範囲外の再配置、順序違反、再配置のない記述子を拒否する。
- TEXT への書込みと、DATA・スタックの実行が fault になる。
- v2／v3 のリーダーは v4 を拒否し、v4 のグラフは v3 の WAL を提供者に選ばない。

## 15. 移行と未決事項

ローダは版で分岐し、v2、v3、v4 を併存させます。v3 の画像の動作は変えません。v3 の実行ファイルは v3 の WAL を必要とします。

Foundation の現状：

- ディスクの `/bin`・`/lib`、起動モジュール（console、fs、init など）は v4 です。**カーネル自身は WAX v2 のまま**です（v4 は supervisor の画像を定めません）。
- `/lib` には各 WAL の v4 版だけを置きます。そのため、`/lib/fnd.1.wal` を import する v3 の画像は起動できません（ABI_MISMATCH）。v3 しか作れないツールチェーン（sol の `build_foundation.py --import-wal`）は、静的リンクの v2 を使うか、自分で v3 の WAL を用意する必要があります。

性能（call ABI 1 との比較）：20 万回のループの所要時間（10 ms 単位、`src32_testbench`、`-O1`）。呼び出し先は `x + 1` を返す関数と、WAL の大域変数に足す関数です。

| ループ | v3 cached | v4 cached | v3 pipeline | v4 pipeline |
|---|---:|---:|---:|---:|
| 呼出しなし | 8 | 7 | 12 | 11 |
| モジュール内の直接呼出し | 20 | 17 | 26 | 23 |
| 関数ポインタ経由 | 20 | 20 | 26 | 27 |
| import の呼出し | 21 | 19 | 28 | 25 |
| 実行ファイルの大域変数 | 9 | 8 | 12 | 11 |
| import の呼出し＋WAL の大域変数 | 24 | 20 | 30 | 26 |

直接呼出し、import、大域変数は v4 が 1 割ほど速く、関数ポインタ経由だけが同程度です。モジュール内の呼出しの扱いは見直しません。

未決事項：

- 移行中に同じ ID の v3 と v4 の WAL を置くファイル名と探し方（OS の仕様で定める）。
- `app.icon` の画像形式。
