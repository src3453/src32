# ブラウザ版エミュレータ（WASM の JIT と WebGPU の VPU）

- **JIT の閾値はバックエンドごとに決める**。ネイティブの「128 回・2^19 サイクルで半減」を WASM で使うと、1 フレームに数十回しか通らないコードが永久にコンパイルされず、`gldemo` は 1 フレーム 11.9 ms のほとんどをインタプリタで過ごした。`bench_emu` だけ見ると native 97% で問題が見えない。フレーム駆動のゲスト（`gldemo`、`desktop`）でも測る。wasm32 は 32 回・2^21（`doc/cpu-jit-design.md`）。
- **命令数には待ちループの省略分も入る**（`spin_skipped`）。JIT で実行した割合は `instructions - spin_skipped` を分母にする。
- **WebGPU の読み戻しは worker を分けないと待てない**。`mapAsync` は同じ worker の event loop が回らないと終わらないので、エミュレータの worker が `Atomics.wait` し、別の worker（`gpu.js`）が読み戻して起こす。`SharedArrayBuffer` のため COOP／COEP が要る。
- **描いた面は GPU に残り、VRAM は古いことがある**。VRAM を直接読み書きするコードを足すときは `src/devices/vpu/vram_sync.rs` の `before_read`／`before_write` を先に呼ぶ（ネイティブでは何もしない）。忘れるとブラウザだけで古い画が出る。
- **WebGPU と CPU の画素差**: GPU 経路はミップマップと LOD を使わない（ネイティブの WGSL 経路と同じ）。`gldemo` の差（最大 8）はこれで、移植の誤りではない。`gldemo -t` は差 0、`pbrdemo` は 1 以下。
- **文字画面の合成は行単位**（`VdpFramebuffer::text_only`、`PcgRenderer::append_row`）。SGC と VPU の面が全部透明のときだけ使う。画素単位の経路と同じ `cell_line` を使うので、表示の変更は `cell_line` に入れる。`text_rows_match_pixel_sampling` が一致を確かめる。
- **HALT 中の 1 命令ステップは進まない**。VSync はフレームの進行が起こすので、「1 フレーム」で割り込みを届ける。
- ブラウザ自動化の「文字入力」は `KeyboardEvent.code` を付けないことがあり、ゲストに届かない。テストでは `code` 付きの `KeyboardEvent` を送る。
- 全テストの同時リンクは、この Windows 機ではページングファイル不足（os error 1455）になり、`found invalid metadata` や `crate ... rlib` の見かけのエラーが出る。`-j 4` で通る。
- 検証: `python web/build.py`、`node --test web/tests/emulator.test.mjs`、`web/serve.py` で `/tests/vpu.html`、`cargo test --lib vdp`、`cargo test --test vdp_pcg_scroll`、`cargo test --features jit --test cpu_breakpoints`。
