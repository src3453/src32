# FPGA SDRAM タイミングモデル（`sdram` 設定、`src/sdram.rs`）

仕様は `doc/spec_SDRAM_timing.md`。FPGA 作業用の Issue 不要方針とは別に、これは main のエミュレータ変更。

- RTL は毎回 auto-precharge なので待ち時間はアドレスに依存しない。厳密モデルは `sdram_shared` + `sdram_ctrl` のレジスタ単位の移植。RTL を変えたら `tools/sdram/gen_rtl_trace.py` で fixture を作り直し、`tests/sdram_rtl.rs` を通す。
- L1 の停止サイクル（ミス N+3、ストア/非キャッシュ N-1）は `src32_l1.sv` を一時テストベンチで実測した値（48 MHz で 25/5/7）。その TB はリポジトリに残していない。
- モデル有効時は spin 早送りを切る（飛ばすとストアがメモリに届かず、リフレッシュ位相がずれる）。HALT のアイドルスキップは `cache_stall == 0` のときだけ。
- Icarus は `../oss-cad-suite`（src32-sv の隣）の bin と lib を PATH の先頭に置く。`Downloads/oss-cad-suite` が PATH にあると iverilog が 0xC0000139 で落ちる。
- RTL 側で気づいた点（未修正）: (1) 初期化の AUTO REFRESH が 2 回だが、W9825G6KH データシート A04 §7.1 は 8 回を要求。(2) `2 * REFRESH_CYCLES` を 11 bit に切るため、約 131 MHz 以上では `ref_urgent` の閾値が壊れる（133 MHz で 2078 → 30）。モデルは (2) を再現しない。
- `cargo test --lib` の `cow::tests::rejects_crc_sequence_range_and_base_mismatch` は、この変更前の HEAD でも失敗する。
