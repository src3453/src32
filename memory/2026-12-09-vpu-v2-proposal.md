# VPU v2（プログラマブルシェーダ）提案の経緯

`doc/spec_VPU_v2_proposal.md` に提案を書いた（Draft）。その後採用・実装し、提案書は `doc/spec_VPU.md` §11 に取り込んで削除した（`2026-12-09-vpu-v2-implementation.md`）。

- **現状の VPU は CPU のソフトウェアラスタライザ**（`src/devices/vpu/vpu.rs`、VRAM のバイト列へ直接描く）。`wgpu` は `src/render.rs` の表示合成だけが使う。`doc/spec_VPU.md` §1.1 の「バックエンドに wgpu」は実装と合っていないので、v2 採用時に直す。
- 設計の骨子: 固定のラスタライザ/Z/ROP の前後に、同じ ISA の VS・FS（vec4 binary32、128-bit 固定長命令、分岐なし）。v1 コマンドは標準プログラムの糖衣。
- エミュレータは「参照インタプリタ（規範）→ Cranelift（Exact）→ WGSL compute（Approximate、任意）」の順。WGSL は IEEE の厳密一致、融合、denormal を保証せず、VRAM の一貫性（読み戻し）も要るため、規範にしない。既定は CPU バックエンドで、GPU のない CI やヘッドレスのゲストテストを GPU に依存させない。
- 決定性のため、非融合 `MAD`、FTZ/DAZ、top-left rule とサブピクセル 4-bit を契約にする案。v1 の描画結果が変わりうるので、互換の扱いは未決（提案書 §10 の 3）。
- この worktree は FPGA 用なので、FPGA との一致を基準に未決事項（超越関数の精度など）を決める。
- 採用が決まったら: 提案書を v1 仕様へ章として取り込んで削除し、`tools/` にシェーダアセンブラを足す。
