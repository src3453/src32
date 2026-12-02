# ゲームエンジン CGE（Rust）の仕様草案 doc/spec_CGE.md

- 状態: 草案のみ。コード、Foundation API の本文（`spec_Foundation_API.md`）は未変更。§12 のデバイス API は実装時に API 仕様の該当節へ移し、そちらを正にする。Issue は #208（仕様草案まで。実装は各フェーズで別 Issue）。
- **Rust のエンジンは WAL にできない**: WAL はロード時の再配置がなく（WAX v3 §3.1 は relocation を WAX だけに適用）、vtable や `&'static str` の表のようにアドレスを含む静的データを持てない（Lua の #195 と同じ壁）。エンジンはゲームごとに静的リンクする。WAX（再配置可能、kind 0 のデータ再配置あり）なら問題ない。
- Rust の制約で設計が決まった点: アトミックがない（`Arc` なし）→ シングルスレッド。FPU がなく `f32` は SoftFloat → エンジンは 16.16 固定小数点で計算し、VPU に渡す binary32 は整数演算で組み立てる（SoftFloat を呼ばない）。`core::fmt` は数十 KB → 実行時の経路で使わない。
- C に戻す判断基準（速度 1.3 倍以内、2D 見本の WAX 512 KiB 以下など）は仮の値。bench-c-rust の Rust/C 比（1.4〜1.5 倍）はレジスタ割り当て（2026-11-22）より前の計測なので、フェーズ 0 で測り直す。
- **VRAM の重なり**: INDEX8 ビットマップ（`0x00000〜0x12BFF`）は PCG の文字セル・属性（`0x00000〜0x02FFF`）と重なる。PCG を HUD に使うシーンの BG は RGB555（`0x100000`）にする。ビットマップ GP にはスクロールレジスタがないので、スクロールは DMAC BitBlt で全面を描き直す。
- **PeC FIFO の持ち主**: 今は console サービス（`con_pcg.c` の `con_pcg_poll_key`）が FIFO を直接読んで捨てている。`/dev/input` を入れるなら、カーネルのドライバを唯一の読み手にして console へ配る形にしないと、ゲームと console がイベントを奪い合う。FPGA（`FND_CON_TANG`）には PeC の FIFO がない。
- `/dev/vpu` は `SET_TARGET`（0x03）、`DRAW_TRIANGLES`（0x10）、`DRAW_INDEXED`（0x11）を拒否する。どれもシステムの物理アドレスを含み、ユーザーが任意の RAM を読んだり VRAM を壊したりできるため。
- 操作コードの空き（API §2.3）: `0x1500〜`（入力）、`0x1600〜`（VPU）。fb0 に `0x1104`、sgc に `0x1204〜0x1206` を足す案。
- testbench にはゲームパッドとマウスの入力手段がない（`--type` はキーボードだけ）。`/dev/input` のテストには先にオプションを足す必要がある。
