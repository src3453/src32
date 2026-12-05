# SLINK の FPGA 実装と実機確認（UART FIFO・IRQ3・slinkfsd の優先度）

RTL は隣の `src32-sv`（`soc/pec_uart.sv`、`soc/soc_top.sv`）。BIOS の切り替えと MONITOR は未実装。

- UART の FIFO は BSRAM で、先頭は登録読み出し。書いた byte は 1 サイクル遅れて数えるので、数えた先頭は必ず読み出しレジスタにある。
- エミュレータが基準: `tests/uart_golden_trace.rs` がレジスタと IRQ3 の記録を作り、`src32-sv` の `python scripts/run_uart_golden.py` が RTL で再生する。エミュレータに無い溢れと線の速度は `sim/tb_uart.sv` だけが確かめる。
- 合成は `python scripts/build_fpga.py --place-option 3` で成功した（clk_sys 48.012 MHz、余裕は小さい）。既定の 2 は配線で `ERROR (PR0004) There are total 0 unrouted nets` となった。`gw_sh` の 2 本同時実行は片方が何も出さず 1 秒で失敗した（原因未確認）。
- `slinkfsd` をサービス優先度にすると、書き込み中はアプリのシェルが動けず端末のエコーが約 16 秒止まる。優先度は厳密なので、常に処理があるデーモンはアプリ優先度にする。直した後は約 1 秒。エミュレータのテストはこの遅れを測らない。
- 実機の速度は書き込み約 11 KiB/s（端末を併用すると約 6）、読み出し約 24 KiB/s。
- 旧 BIOS は `00` 区切りを無視しないので、SLINK 接続中のリセットは危険（フレームがコマンドになる）。
- 実機テストは RAM ディスクの `/slink-test` だけに書く。ボードがモニターなら `--manifest` で読み込みから行う。

検証（`src32-sv` で）:

```
python scripts/run_uart_golden.py
python scripts/run_soc_sim.py
python scripts/test_slink_board.py COM7 --manifest ../foundation-fpga/target/foundation-fpga-slink/fpga-boot.json
python scripts/test_foundation_board.py COM7 --vdp
```
