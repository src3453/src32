# fnd-gui: 方針（即時モード）、VDP 640×480 ビットマップ、libgui コア

- 仕様は `doc/spec_Foundation_gui.md`。ビットマップは 640×480 を基本にする決定で、VDP に `BITMAP_COLOR_MODE`=3（INDEX8 640×480、VRAM `0x130000`〜`0x17AFFF`）を足した（`src/devices/vdp/{gp,reg,vdp}.rs`）。この範囲は RGB555（`0x100000`〜）・SGC スプライトプール（〜`0xFFFFF`）・RGB888（`0x200000`〜）・全角フォント（`0x200000` 以降）と重ならない。選ぶと SGC/VPU の `RESOLUTION` によらず合成フレームが 640×480 になり 1:1 で表示する。範囲外の値は無視してエラー bit。回帰は `cargo test --lib devices::vdp`。`/dev/fb0`、カーネル `FB_BLIT`、FPGA RTL は未対応。
- 設計を決めた事実: DMAC（BitBlt）はバスマスタでユーザーに付与できない／IPC は 4096 byte で共有メモリなし／VRAM の MMIO 付与は 1 プロセスだけ／WAL は再配置がなく vtable 等を持てない／SGC は読み戻し・クリップ・BitBlt なし。このため、窓の画素はサーバーが持ち、クライアントは描画コマンドを送る（X のモデル）。
- libgui は **即時モード＋イベント駆動＋group 単位の差分**（`foundation/lib/gui/gui.c`、`foundation/include/foundation/libgui.h`）。`gui_ctx` は固定長の自己完結構造体（約 12 KiB）で静的状態なし。`gui_end` は前回の group と ID で突き合わせ、新規・消滅・ハッシュ変化の外接矩形を damage にする。
- 落とし穴: 描画順（painter order）だけの変化は検出しない（`gui_invalidate` が必要）。group が 128、コマンドが 256 を超えると `overflow` で全画面 damage。同じ ID は 1 フレームに 1 回（同じラベルは `gui_push_id` で分ける）。`pressed`／`released` は変化なので、イベントの次の 1 フレームも「入力が変わった」として走る（意図した動作）。
- 検証: `python3 -m unittest discover -s foundation/tests/libgui -v`（ホスト C のみ）。SRC32 向けにも `driver.py` で `memcpy`／`memset` 参照なしでコンパイルできることを確認済み（WAL 化・Foundation 上の実行テストは未）。
- 作業中の事故: `cargo fmt -- <ファイル>` はクレート全体を整形する。個別ファイルだけなら `rustfmt --edition 2021 <ファイル>` を使う。

## fb0 形式 3 と FB_BLIT（カーネル）

- `foundation/kernel/fb.c`: 形式 3 = INDEX8 640×480（VRAM `0x130000`）。`FB_BLIT`（`0x1105`）は 8 ビット形式の FILL／COPY／DATA、ROP、キー。DMAC ch1 の BitBlt を使い、使えなければ CPU。応答 `a0` が 1 なら DMAC、0 なら CPU。契約は API §9.1。
- 落とし穴: ①`fnd_fb_blit_op` は 4 KiB のバッファを持つので、`static inline` のままだと呼び出し箇所ごとにスタックへ複製され、`main` の入口で保護 fault（`CAUSE 0x80060002`＝U の書き込み）になる。`noinline` にした。②同じ行が重なる COPY は DMAC の順序では壊れるので CPU（`dy == sy` かつ x が重なる）。縦に重なる COPY は、宛先が下なら下の行から負 stride で DMAC に渡す。③DMAC がエラーで止まったら再試行しない（XOR やキーは再実行で結果が変わる）。④`FND_FB_BLIT_NO_DMA` は CPU 経路を強制するテスト用 flag で、同じ参照モデルで両経路を比べる。
- 検証: `SRC32_TESTBENCH=target/release/src32_testbench python3 -m unittest discover -s foundation/tests/fb -v`（`FND_MM=nommu` も）。testbench は VDP のモード 3 を含む版へ作り直す（`cargo build --release --bin src32_testbench`）。FPGA の RTL は未対応（形式 3 は NO_MEDIA、DMAC が無ければ CPU 経路）。

## libgui の WAL 化

- `foundation/lib/gui/{gui.exports,build.py}`、`boot/build.py` の `LIBS` に `gui`、`launcher.py` の説明。WAL は他を import しない（rle と同じ型）。静的データなし（vtable・文字列表なし）なので再配置のない WAL でそのまま動く。
- WAL ABI は 32 ビット整数とポインタだけ: 矩形を値で返していた `gui_next_rect` を出力ポインタ版に変えた（`gui.exports` はその形）。ABI を足すときは末尾へ。
- ゲストテスト `foundation/tests/libgui/guest.c`: WAL が RAM の surface へ描き、damage の矩形だけを `FB_BLIT` DATA で `/dev/fb0`（形式 3）へ送る。testbench の `--expect-pixel` で画面の画素（背景、hot、active、枠）を確認する。**`/dev/fb0` を開いている間にコンソールへ書いた文字は、close で PCG 領域が復元されて消える**ので、`fnd_close(fb)` の後で `fnd_con_write` する。
- 検証: `SRC32_TESTBENCH=target/release/src32_testbench python3 -m unittest discover -s foundation/tests/libgui -v`（`FND_MM=nommu` も）。`foundation/tests/launcher` の 2 件（`keymap` の説明なし、`run.py` の `--commands` 転送）はこの変更の前から失敗している。

## guisrv（ディスプレイサーバー）

- `foundation/services/gui/main.c`（boot モジュール `guisrv`、`boot/build.py` の `specs`、FPGA では `None` で除外）、プロトコルは `foundation/include/foundation/guisrv.h`、契約は `doc/spec_Foundation_gui.md` §5。libgui に `gui_exec`（コマンド列を背景塗りなしで実行）と `GUI_OP_*` を足し、サーバーは `gui.c` を静的リンクする（boot モジュールは WAL を import できない）。
- 設計: 窓の画素はサーバー側のバッファ、クライアントは libgui が記録したコマンド列を送る（IPC は 4096 byte・共有メモリなし）。RAM のシャドウ画面に painter 順で合成し、変わった矩形だけ `FB_BLIT` で送る。カーソルは送るときに重ねるのでシャドウは汚れない。fb0 と入力はセッション（最初の窓〜最後の窓）の間だけ保持する。
- 落とし穴: ①boot モジュールを足すと `ps`／`top` の行数、PID の桁（`%5d`）、`foundation/tests/disk` のモジュール一覧と caps が変わるので、期待値を更新した（`test_shell.py`、`test_disk_boot.py`）。②nommu（スロット）では guisrv の arena（heap hint 2 MiB）が低位メモリを取るので、テストのゲストの固定 origin を `0x800000` から `0xA00000`（stack-top `0xE00000`）へ上げた。実際のコマンドは PIE なので影響しない。③受信のタイムアウトを使うので、セッション中は他の要求がなくても 1 tick ごとにループが回る（入力のポーリング）。セッションがなければ FOREVER で眠る。④`/dev/fb0` を開いている間のコンソール出力は close で消えるので、ゲストは最後の窓を破棄してから `fnd_con_write` する。
- 検証: `SRC32_TESTBENCH=target/release/src32_testbench python3 -m unittest discover -s foundation/tests/guisrv -v`（`FND_MM=nommu` も）。重なり・カーソル・ドラッグは `--expect-pixel`、イベントは `--mouse`／`--key` で確かめる。`foundation/tests/boot` の 1 件（`test_launcher_forwards_all_directories_and_capacity`）は macOS の `/private` パスで、この変更の前から失敗している。

## デスクトップシェル（`/bin/desktop`、`calc`、`about`）

- 構成: guisrv に窓フラグ（BARE／TOP／BACK）、`GUIS_LIST`／`GUIS_WATCH`／`GUIS_ACTIVATE` を足し、`foundation/bin/desktop.c` が 3 種類の BARE 窓（背景＝BACK、タスクバー＝TOP、Start メニュー＝TOP のポップアップ）を持つクライアントになる。アプリは `/bin/*.wax` を `fnd_proc_exec`（子の終了は `fnd_sys_wait(h, 0, ...)` で回収）。`boot/build.py` の `GUI_COMMANDS`（fnd と gui の WAL を import）。クライアント共通の入力変換は `guis_input_apply`／`guis_input_frame_done`（`guisrv.h`）。
- 落とし穴: ①BARE 窓はフォーカスを取らない（キーを受けない）。窓の破棄後のフォーカスは `top_focusable()` で選ぶ（TOP のタスクバーを選ばない）。②サーバーは窓を層（BACK<通常<TOP）ごとに並べるので、`raise`／`create` は `insert_z` を通す。③libgui のボタンは「押した窓で離した」ときだけ反応するので、クライアントは DOWN/UP のたびに 1 フレーム回す（pressed／released は 1 フレームで消す）。④窓の外へ出たときの MOUSE_LEAVE はなく、ホバー表示が残る（未決）。⑤WAX の静的な文字列ポインタ表は避け、`switch` で返す形にした。
- 検証: `SRC32_TESTBENCH=$PWD/target/release/src32_testbench python3 -m unittest discover -s foundation/tests/desktop -v`（`FND_MM=nommu` も）。`--mouse` で押して `--expect-pixel` で窓・タスクバーボタンの色を確かめる。

## ドラッグの枠線表示、ターミナル、ファイラ

- guisrv のドラッグ: 窓は動かさず `outline_on`／`outline_x,y` の枠（2 px 市松）を `flush` でカーソルと同様に重ねる。枠を動かすときは、先に新しい座標へ更新してから旧枠の 4 辺を `flush`（旧枠は消え、新枠と重なる所だけ残る）→ 新枠の 4 辺を `flush`。離したときに `move_window`。
- `/bin/terminal`: Foundation の `shell` はコンソールの `getkey` を直接読むので窓の中では動かない。そこで terminal は自前の行エディタ＋コマンド実行（`cd`/`clear`/`exit`/`help` と `/bin/<name>.wax`）。子の入出力は pipe サービス（`FND_PIPE_OPEN` を 2 回: 読み端→書き端）で、stdout／stderr は同じ書き端、stdin は別の pipe。exec 後に自分側の `ow`／`ir` を閉じないと EOF が来ない。pipe の読みは窓のイベントと同時に待てないので、読み取りスレッド（`fnd_sys_thread_create`）がリングへ書き、メインループは実行中だけ `guis_next_event(.., 0)` ＋ `fnd_sys_sleep(1)` でポーリングする。画面は 64×20 の文字配列を行ごとの `gui_label`（id = 行番号）で出す。
- 落とし穴: ①`FND_MAX_PROCS` 10 では boot モジュール 7 ＋ shell ＋ desktop ＋ terminal で満杯になり、`exec` が `FND_E_LIMIT`（"limit exceeded"）になる。16 プロセス／24 スレッドへ増やした（以前の記録にある「12 にすると PIE 配置の期待が崩れる」は `tools/llvm-src32` の `test_foundation_wax_loader` の側で確認すること）。②入力は 1 tick 分の押下ビットマップなので、同じ tick に押された複数キーの順序は usage 順になる（テストではキー間を 3 フレーム空け、サーバーが忙しい間に溜まらないよう入力開始を遅らせる）。③`FND_E_LIMIT` は exec の失敗として端末に "echo: limit exceeded" と出るので、原因の切り分けにはまずプロセス数を疑う。
- テストの文字画素: `test_desktop.py` の `glyph_points` が `assets/unifont-bmp.chr` から点灯／消灯画素を 1 つずつ選ぶ。画像で見たいときは `DESKTOP_DUMP=<path>.ppm` を付けると `--dump-framebuffer` で書き出し（画素の期待は外す）、PPM を PNG にして見る。
