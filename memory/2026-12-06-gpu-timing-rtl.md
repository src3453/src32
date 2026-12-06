# SGC／VPU の実行時間モデル（RTL 実測、`gpu_timing: rtl`）

- RTL（`../src32-sv`、Icarus）で SGC と VPU のサイクルを測り、エミュレータへ入れた。式・定数・仮定は `doc/spec_gpu_timing.md`、実装は `src/devices/gpu_timing.rs`、測定ハーネスは `tools/rtl-timing/`、結果は `tools/rtl-timing/results/*.json`。
- 契約: 既定（`off`）は従来どおり即時実行で速度も変わらない。`rtl` では画素は即時に書かれ、BUSY と FIFO 残量（SGC 0x24、VPU 0x0C）だけが RTL のサイクル数に従う。FIFO 容量超過は FIFO_FULL（語は捨てる）。時計は `Bus::cycle_clock`（48 MHz）。`rtl` のときだけ SGC／VPU の MMIO が `is_timing_insensitive() == false`（Bus がアクセス前に時刻を同期する）。
- 測って分かったこと: SGC は 1 画素 1 サイクル（RECT／TRIANGLE の外接矩形、LINE は全長）で整数の定数がぴったり合う。楕円は 1 画素 3 サイクル。VPU は桁違いに遅い: 被覆画素 1 つにつきフラット 157、グーロー 465、テクスチャ 335〜379 サイクル（64 ビット除算 2 回が支配）。T&L は 1 枚 1.5 万（ライトなし）〜 6 万サイクル。64×64 のグーロー三角形は 1 フレームを超える。
- 落とし穴: ①RTL の SGC／VPU は 320×240 だけで、SoC に統合されていない（`soc_top.sv` に SGC がない）。測定は理想メモリ（ack=1、ready=1）で、640×480 とクリップ矩形は面積への外挿。②VPU の RTL は段が別モジュールで直列に足しただけ。CLEAR／アップロード／SET_TARGET は RTL に回路がなく仮定値。スプライトは未モデル。③`SGC_RECT` の定数は SET_COLOR（2 サイクル）を含まない合計。測定ケースは SET_COLOR 付きなので 17 + 面積 + 2 と読む。④フラットシェーダだけ三角形の形で 1 画素あたり約 1 サイクル揺れる（テストの許容）。
- 未検証: `gpu_timing: rtl` での `foundation/tests/*`（カーネルの SGC ドライバは BUSY／FIFO の空きで `E_BUSY`／`E_WOULD_BLOCK` を返すので、呼び出し側の再試行が要る場合がある）。`cow::tests::rejects_crc_sequence_range_and_base_mismatch` はこの変更の前から失敗。
- 検証: `cargo test --lib gpu_timing`（式と JSON）、`cargo test --lib vdp::tests`（BUSY・FIFO・オーバーフロー）、測定の再現は `python tools/rtl-timing/measure_sgc.py` と `measure_vpu.py`。
