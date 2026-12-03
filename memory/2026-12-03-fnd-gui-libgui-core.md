# fnd-gui: 方針（即時モード）、VDP 640×480 ビットマップ、libgui コア

- 仕様は `doc/spec_Foundation_gui.md`。ビットマップは 640×480 を基本にする決定で、VDP に `BITMAP_COLOR_MODE`=3（INDEX8 640×480、VRAM `0x130000`〜`0x17AFFF`）を足した（`src/devices/vdp/{gp,reg,vdp}.rs`）。この範囲は RGB555（`0x100000`〜）・SGC スプライトプール（〜`0xFFFFF`）・RGB888（`0x200000`〜）・全角フォント（`0x200000` 以降）と重ならない。選ぶと SGC/VPU の `RESOLUTION` によらず合成フレームが 640×480 になり 1:1 で表示する。範囲外の値は無視してエラー bit。回帰は `cargo test --lib devices::vdp`。`/dev/fb0`、カーネル `FB_BLIT`、FPGA RTL は未対応。
- 設計を決めた事実: DMAC（BitBlt）はバスマスタでユーザーに付与できない／IPC は 4096 byte で共有メモリなし／VRAM の MMIO 付与は 1 プロセスだけ／WAL は再配置がなく vtable 等を持てない／SGC は読み戻し・クリップ・BitBlt なし。このため、窓の画素はサーバーが持ち、クライアントは描画コマンドを送る（X のモデル）。
- libgui は **即時モード＋イベント駆動＋group 単位の差分**（`foundation/lib/gui/gui.c`、`foundation/include/foundation/libgui.h`）。`gui_ctx` は固定長の自己完結構造体（約 12 KiB）で静的状態なし。`gui_end` は前回の group と ID で突き合わせ、新規・消滅・ハッシュ変化の外接矩形を damage にする。
- 落とし穴: 描画順（painter order）だけの変化は検出しない（`gui_invalidate` が必要）。group が 128、コマンドが 256 を超えると `overflow` で全画面 damage。同じ ID は 1 フレームに 1 回（同じラベルは `gui_push_id` で分ける）。`pressed`／`released` は変化なので、イベントの次の 1 フレームも「入力が変わった」として走る（意図した動作）。
- 検証: `python3 -m unittest discover -s foundation/tests/libgui -v`（ホスト C のみ）。SRC32 向けにも `driver.py` で `memcpy`／`memset` 参照なしでコンパイルできることを確認済み（WAL 化・Foundation 上の実行テストは未）。
- 作業中の事故: `cargo fmt -- <ファイル>` はクレート全体を整形する。個別ファイルだけなら `rustfmt --edition 2021 <ファイル>` を使う。
