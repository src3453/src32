# advge 仕様 v1（ADV/NVL 実装済み、RPG は設計のみ）

Foundation 上の 2D ゲームエンジン advge と、その本体ライブラリ libadvge の仕様です。Ren'Py のような会話劇（ADV／NVL）と、RPG ツクールのようなマップ型 RPG を、1 つの小さな DSL と式言語で書きます。v1 で動くのは ADV／NVL で、RPG は §11 の設計だけです。

- コマンド: `advge [-c] [-n] game.adv|directory`（`foundation/bin/advge.c`）
- ライブラリ: WAL「advge」1.0（`/lib/advge.1.wal`、`foundation/lib/advge`、ヘッダ `foundation/include/foundation/libadvge.h`）
- 画像変換（ホスト）: `tools/advge/aimg.py`
- サンプル: `/usr/share/advge/demo`（`foundation/lib/advge/demo/make_demo.py` がビルド時に作る）
- テスト: `foundation/tests/advge`

## 1. 目標

1. **書きやすさ**: 台詞は文字列を 1 行書くだけ。字下げでブロックを作り、ラベル・ジャンプ・選択肢・変数・条件だけで分岐を書ける。
2. **ハードウェアの活用**: 画像の合成は DMAC（`FB_BLIT` の POOL 転送）、文字と窓は SGC の FIFO（RECT／GLYPH）に任せ、CPU は台本の実行と差分の管理だけをする。
3. **libgui の活用**: 画面の UI は libgui の即時モード（グループ・id・ダメージ矩形）で組み、変わった矩形だけを SGC で描き直す。
4. **検証できる核**: 翻訳器と VM（`script.c`）は OS に依存しない純粋な C で、ホストでもテストできる。

## 2. 構成

```
advge.wax (import fnd, advge)
  └─ libadvge (WAL "advge"; import fnd)
       ├─ script.c  DSL の翻訳器と VM（OS 非依存）
       ├─ engine.c  画面・入力・セーブ・タイトル・ゲームメニュー
       └─ lib/gui/gui.c を静的に内蔵（WAL「gui」は import しない）
```

libadvge は libgui を import せず、`gui.c` を自分の中にリンクします。WAX v4 のプロセスは領域が 8 つまでなので、advge.wax → advge → gui → fnd と WAL を連ねると収まりません。

### 2.1 画面の 2 面

| 面 | 中身 | 描き方 |
|---|---|---|
| 下: `/dev/fb0` 形式 3（640×480 INDEX8、GP0） | 背景と立ち絵 | 画像を SGC の窓プール（VRAM `0x240000`〜`0x3FFFFF`）に展開しておき、`FB_BLIT` の POOL（kind 3）で合成。立ち絵はカラーキー 0 を飛ばす |
| 上: SGC の描画面（INDEX8、640×480） | メッセージ窓、名前、選択肢、メニュー、カーソル | FIFO の `SCREEN_FILL`（クリップ内）、`RECT`、`GLYPH`、`TRIANGLE`。色 0 は透明で下の面が見える |

UI の更新は libgui のダメージ矩形ごとに `SET_CLIP` → `SCREEN_FILL 0` → 矩形に触れる描画命令の再実行、の順です。画像側は場面・立ち絵の変化した矩形だけを `FILL`（背景が全面でないとき黒）→ 背景 → 立ち絵の順に再合成します。

窓プールは 24 区画をオフセット順に持ち、空きがなければ固定されていない区画を古い順に追い出します。表示中の背景と立ち絵の区画は固定されます。

### 2.2 パレット（CLUT 256 色、SGC と共有）

| 番号 | 用途 |
|---|---|
| 0 | UI 面では透明、画像面では黒 |
| 1〜8 | UI: black, text, window, border, button, hot, accent, dim（`palette` 文で変更可） |
| 9〜15 | `character ... color` の名前色（定義順に最大 7 色） |
| 16〜255 | 固定の画像パレット `16 + r*40 + g*5 + b`（r 0..5, g 0..7, b 0..4。各成分の値は `i*255/(n-1)`） |

画像は固定パレットで量子化するので、画像ごとに CLUT を書き換えず、何枚でも同時に表示できます。フェードは CLUT 全体を 12 段階で暗くして戻します。

## 3. ゲームの置き方

ゲームはディレクトリで、入口は `main.adv`（UTF-8、1 MiB まで）です。`advge DIR` も `advge DIR/main.adv` も同じです。画像のパスは `main.adv` のあるディレクトリからの相対で、セーブは同じディレクトリの `save1.sav`〜`save6.sav` です。

## 4. DSL

### 4.1 字句

- 1 行 1 文。字下げは空白だけ（タブはエラー）で、`:` で終わる文の次の行から深い字下げがブロックになる。
- `#` から行末は注釈。空行は無視。
- 文字列は `"..."`。エスケープは `\n`、`\"`、`\\` だけ。1 つの文字列は 127 byte まで。
- 台詞の文字列の中の `[name]` は変数の値に置き換わる（変数名だけ。式は書けない）。`[[` は `[` そのもの。
- 名前は英字か `_` で始まり、英数字と `_`、31 byte まで。数は 10 進の非負整数（負は単項 `-`）。

### 4.2 トップレベルの定義

```
title "星降る町の物語"
palette window #182040           # black text window border button hot accent dim
character mio "澪" color #ff9ec8
image bg sky = "images/sky.aim"   # 名前は空白区切りの語。最初の語がタグ
image mio smile = "mio_smile.aim"
default trust = 0                 # 変数の初期値（ゲーム開始時に評価）

label start:
    ...
```

- `label NAME:` の下に本文を書く。実行は `start` から始まる（無ければエラー `no label start`）。ラベルの終わりでは次のラベルへそのまま続き（Ren'Py と同じ）、最後のラベルの終わりでゲームが終わる。
- `image` の最初の語がタグで、同じタグの画像は同時に 1 枚だけ表示される（`show mio sad` は `mio smile` を置き換える）。
- `default` のない変数は初めて使った時点で整数 0。

### 4.3 文

| 文 | 意味 |
|---|---|
| `"text"` | 地の文 |
| `mio "text"` | キャラクターの台詞（名前と名前色が出る） |
| `"名前" "text"` | その場の名前で話す |
| `$ v = 式`（`+=` `-=` `*=` `/=` も） | 変数の代入 |
| `menu:` | 選択肢。最初の行に台詞の形の行を置くと問いかけとして表示する。各選択肢は `"text":`、`"text" if 式:` は式が真のときだけ出る |
| `if 式:` / `elif 式:` / `else:` | 条件分岐 |
| `while 式:` | 繰り返し |
| `scene IMAGE [with fade\|none]` / `scene black` / `scene` | 背景を替え、立ち絵を全部消す |
| `show IMAGE [at left\|center\|right] [with fade]` | 立ち絵を出す（下端揃え。位置を省くと今の位置か中央） |
| `hide TAG [with fade]` | 立ち絵を消す |
| `play music "bgm.sgub"` / `stop music` | BGM の再生と停止（§6.1）。パスは `main.adv` のディレクトリから |
| `jump L` / `call L` / `return` / `end` | 移動、サブルーチン呼び出しと戻り（呼び出し 32 段まで）、終了（タイトルへ） |
| `pause [式]` | 式のフレーム数（60/秒）待つ。省くとプレイヤーが進めるまで |
| `window show` / `window hide` | メッセージ窓の表示 |
| `mode adv` / `mode nvl` | ADV（下部 5 行の窓）と NVL（全面 19 行、ページ送り）の切り替え |
| `nvl clear` | NVL のページを消す |

一番外側の `return` は `end` と同じです。

### 4.4 式

優先順位の低い順に `or`、`and`、`not`、比較（`== != < <= > >=`、連鎖しない）、`+ -`、`* / %`、単項 `-`、一次式（数、文字列、`true`／`false`、変数、`(式)`、関数呼び出し）。

- 値は 32 bit 整数か文字列（127 byte まで）。`+` はどちらかが文字列なら連結。`==` `!=` はどちらかが文字列なら文字列として比べる。他の演算は文字列を 10 進整数として読む。
- 真偽: 整数は 0 以外、文字列は空でないものが真。`and`／`or` は短絡し、結果は 0 か 1。
- 整数演算は 2 の補数で wrap。0 での `/` `%` は実行時エラー。
- 関数: `rand(n)`（0..n-1）、`rand(a, b)`（a..b）、`min(a, b)`、`max(a, b)`、`abs(x)`、`len(s)`（UTF-8 の文字数）、`str(x)`、`int(x)`。乱数は VM の状態で、セーブに含まれる。

### 4.5 エラー

翻訳エラーは最初の 1 つを行番号つきで報告します（`advge: PATH:LINE: message`）。実行時エラー（0 除算、`rand` の空の範囲、呼び出しの深すぎ、画像が読めないなど）は画面に通知を出し、キーを待ってから `FND_E_FORMAT` で終わります。待ちなしに 100000 文を実行すると無限ループとしてエラーにします。

## 5. VM とイベント

`adv_compile` が台本を命令列（`adv_insn`）と式のバイトコードに翻訳し、`adv_vm_next` が次の「見える出来事」まで実行してイベントを返します。エンジンはイベントを画面に反映し、選択肢なら `adv_vm_choose` で答えを渡します。

| イベント | 内容 |
|---|---|
| `ADV_EV_SAY` | a キャラクター（-1 なし）、b 文字列、c その場の名前（-1 なし） |
| `ADV_EV_MENU` | 選択肢（表示するものだけ）と問いかけ |
| `ADV_EV_SCENE` / `SHOW` / `HIDE` | 画像、トランジション、位置／タグ |
| `ADV_EV_PAUSE` | フレーム数（-1 は入力待ち） |
| `ADV_EV_WINDOW` / `MODE` / `NVL_CLEAR` | 窓・モード |
| `ADV_EV_MUSIC` | a BGM のパス（文字列、-1 は停止） |
| `ADV_EV_END` | 終了 |
| `ADV_EV_ERROR` | `vm->err` に行と文言 |

各イベントは自分の文の番号 `pc` を持ちます。セーブはこの `pc` を保存し、ロードするとその文から再実行します（台詞なら同じ台詞を出し直す）。

## 6. 画面と操作

- ADV: 窓 (20,340)-(620,464)、本文 (36,352) から 22 px 行で 5 行、名前は窓の上の名前枠。NVL: (20,20)-(620,460) に 19 行で、ページがあふれたら入力を待って新しいページ。
- 文字は 1 フレーム 2 文字ずつ出し、表示し終わると送りマークが点滅します。GLYPH は Unifont と Jiskan16 の 16 px（ASCII は 8 px 幅）。
- 選択肢は (120, y) から幅 400・高さ 30 の行を 36 px 間隔で中央付近に並べます。

| 操作 | キー | マウス | パッド |
|---|---|---|---|
| 進む・決定 | Enter, Space, テンキー Enter | 左クリック | A |
| 選択の移動 | ↑ ↓ | 指す | ↑ ↓ |
| ゲームメニュー（戻る） | Esc | 右クリック | Start |
| スキップ（押している間） | Ctrl | | |

ゲームメニューは「セーブ／ロード／タイトルへ／ゲーム終了／もどる」、タイトルは「はじめから／つづきから／おわる」です。`image title = "..."` があればタイトルの背景になります。`-n` はタイトルを出さずに始めます。

### 6.1 音楽

BGM は SGUB（[SGUB](spec_SGUB.md) v1〜v4、[sgubplay](spec_Foundation_sgubplay.md) が再生できる範囲）です。エンジンは `/bin/sgubplay.wax -b FILE` を子プロセスとして起動し、停止・曲の変更・タイトルへ戻る・終了のときに kill して終了を待ちます（`/dev/sgu` は排他で、閉じると両 SGU が無音になります）。

- 再生中の曲と同じ `play music` は何もせず、曲は続きます。
- ループは SGUB のリピートフラグで決まります。ループしない曲は終わると無音になります。
- ファイルがない・SGUB でない・`sgubplay` を起動できないときは実行時エラー `cannot play music` です。ヘッダより後が壊れた曲は、プレイヤーがエラーを出して終わり、ゲームは無音で続きます。
- `/dev/sgu` を開くと全チャンネルが停止状態になります。波形テーブルのチャンネルも、曲が `PCM_CONTROL`（0x19）の bit0 に 1 を書くまで鳴りません。

## 7. セーブ形式（big-endian）

```
"ADVG" u32 version=2
char snippet[64]           スロット一覧に出す最後の台詞
i32 bg, u32 (window<<8 | mode), u32 nspr, (i32 tag, i32 image, i32 pos) × nspr
i32 music                   BGM のパスの文字列オフセット（-1 なし。version 1 にはない）
-- VM --
"ADVS" u32 version=1, u32 checksum (main.adv の FNV-1a), i32 pc, u32 rng,
u32 sp, i32 calls[sp],
u32 nvar, 各変数: u32 (type<<24 | len), i32 int, 文字列 (4 byte 境界まで詰める)
```

チェックサムが違う（台本を書き換えた）セーブはロードを拒みます。

## 8. 画像形式 `.aim`（big-endian）

```
"AIM1" u16 width u16 height u8 flags u8 encoding u16 0
```

- flags bit0: 透過あり（番号 0 が透明）。encoding 0: 生の画素、1: 全体を PackBits で圧縮。画素は §2.2 の番号で、行は幅ちょうど。最大 640×480。
- ホストで `python tools/advge/aimg.py in.png out.aim [--no-dither]`（Pillow が必要）。固定パレットに 4×4 Bayer ディザで量子化し、アルファ 128 未満を透明にする。

## 9. ライブラリ API（WAL「advge」1.0）

```c
int32_t adv_load(const char *path, void **game, adv_error *err); /* 台本の読み込みと翻訳 */
int32_t adv_play(void *game, uint32_t flags, adv_error *err);    /* ADV_PLAY_NO_TITLE */
void    adv_free(void *game);
int32_t adv_info(void *game, int32_t *labels);                   /* 文の数とラベルの数 */
```

`adv_play` は `/dev/fb0`、`/dev/sgc`、`/dev/input`（GRAB）を開き、終わると閉じます。翻訳器と VM の関数（`adv_compile`、`adv_vm_*` など）はヘッダにありますが export せず、ホストのテストと libadvge 内部で使います。

上限（`libadvge.h`）: 命令 8192、ラベル 512、変数 256、画像 256、タグ 128、キャラクター 32、選択肢 16、呼び出し 32 段、文字列プール 128 KiB、式プール 32 KiB、同時に出す立ち絵 8。

## 10. libgui への追加（「gui」1.2）

UI のために `gui_panel`（塗りと枠の矩形）と `gui_text`（色つき文字列）を libgui に足しました（[libgui](spec_Foundation_gui.md) §6.3）。

## 11. RPG（設計、未実装）

ADV と同じ DSL・VM・セーブの上に、マップとイベントを足します。

- **マップ**: `tileset NAME = "tiles.aim" 16` と `map NAME = "town.map"`（タイル番号の層 2 枚＋通行・イベント層）。描画は SGC の窓プールにタイル集を置き、画面のタイルを `FB_BLIT` POOL で並べる。スクロールは変化した列と行だけを描く。
- **イベント**: `event NAME at X Y [on touch|action|auto]:` の下に ADV と同じ文を書く。`move`、`face`、`wait`、`transfer MAP X Y`、`item`／`gold`、`battle`。台詞・選択肢・変数はそのまま使える。
- **キャラクターの歩行**: 歩行画像（4 方向×3 枚）、タイル単位の移動と補間、衝突は通行層。
- **戦闘**: `enemy` と `troop` の定義、ターン制のコマンド戦闘を libadvge の組み込み画面で。式言語でダメージ式を書ける。
- **セーブ**: VM の状態にマップ名、位置、向き、イベントの自己スイッチを足す（形式の version を上げる）。

## 12. 今後

- ディゾルブなどフェード以外のトランジション、効果音（`sgubplay` は両 SGU を占有するので、別の仕組みが必要）、タイトル画面の BGM、バックログ、既読スキップ、複数ファイルの台本（`include`）。
- FPGA（Tang）には SGC と BitBlt がないので未対応。

## 13. 単体ゲームイメージ

`boot/build.py --game DIR` は、DIR（`main.adv` を含む）のゲームだけを動かす最小の Foundation を作ります。

```powershell
python foundation/run.py --game path/to/game [--disk] [--build-only]
```

```powershell
python foundation/boot/build.py OUT --game path/to/game
```

| 含むもの | 内容 |
|---|---|
| モジュール | console（全角フォントなし、`FND_CON_NARROW`）、disk、fs、init |
| `/bin`・`/lib` | `advge.wax`、`sgubplay.wax`、`fnd.1.wal`、`advge.1.wal` |
| ゲーム | DIR を `/game` に（`*.sav` は除く）。`--root` のファイルも加わる |
| カーネル | UART/SLINK・CNET・VPU・PeC ストリーム（trng、prng、uart0）のドライバを除き、`kernel/minimal.c` が代わりに `FND_E_UNSUPPORTED` を返す |

init はシェルの代わりに `advge /game` を起動し、終わると起動し直します（「おわる」はタイトルに戻るのと同じ見え方になります）。失敗で終わったときは、エラーを 5 秒残してから起動し直します。出力は通常のビルドと同じ `foundation.wax`（直接ロード）と `foundation.img`（BIOS から起動）です。ディスクは 8 MiB が既定で、大きいゲームは `--disk-blocks` で広げます。SGC がない Tang Console は対象外です。
