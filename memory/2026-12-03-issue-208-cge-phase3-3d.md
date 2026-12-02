# CGE フェーズ 3: `/dev/vpu`、`cge` の 3D、`examples/cge-3d`（Issue #208 の続き）

- 実装: `foundation/kernel/vpu.c`（新規）、`foundation/include/foundation/vpu.h`、`sdk/rust/cge/src/{camera,vpu}.rs`、`sdk/rust/cge-fnd` の `Vpu`、`examples/cge-3d`。API の正は `doc/spec_Foundation_API.md` §9.9、設計は `doc/spec_CGE.md` §12.4。テストは `foundation/tests/vpu`（`FND_MM=nommu` も）と `foundation/tests/rust` の `cge_3d`。
- **`ST_WRITE` はコマンドの先頭からしか受け付けない**。ドライバは呼び出しごとに最初の語を header として opcode と長さを読み、FIFO に入る完全なコマンドだけを積む。したがって呼び出し側（`fnd_vpu_submit`／`cge_fnd::Vpu::submit`）は 1024 語（`FND_IPC_MAX_DATA/4`）で機械的に切らず、**コマンド境界で切る**。これを怠ると、matrix ID の 0 が END と解釈され、続く binary32 が opcode として BAD_ARG になる（`cge3d` の最初の実装で踏んだ）。
- 1 コマンドは 1 回の IPC（4096 bytes = 1024 語）に収まる必要がある。それ以上の `MODEL_UPLOAD`／`TEXTURE_UPLOAD` はこの API では送れない。例の立方体は 12 三角形 = 338 語で収まる。
- **`SET_TARGET` はドライバ専用**。open／`VPU_RESET`／`VPU_SET_RESOLUTION` が §10.1 の領域を設定する。ユーザーの `SET_TARGET` は BAD_ARG。VRAM が Low の Z 末尾 `0x396000` 未満なら open は NO_MEDIA、High は `0x388000`。
- **`/dev` のノードは `foundation/fs/vfs.c` の表**。ドライバと `dev.vpu` の lookup を足しても、表に `vpu` を足さないと `fnd_file_open("/dev/vpu")` は NOT_FOUND（-10）になる。`foundation/tests/fs` の `/dev` 列挙の期待値も更新する。
- カーネルの `.c` 一覧は `foundation/boot/build.py`、`foundation/CMakeLists.txt`、`foundation/tests/{code,crypt,lzma,panic,rle}`、`tools/llvm-src32/test_toolchain.py` にある。`vpu.c` を全部に足す。
- エミュレータの VPU は `SET_TARGET` を検証して記録するだけ（描画は VDP が合成する内部 RGBA プレーン）。`vram_size` を `Vdp::with_vram_size` から渡して範囲・重複を検査する。`NOP`（0x7F）は payload を消費して何もしない（以前は COMMAND_ERROR にしていた）。
- **VPU の FIFO_DATA は 32-bit ストアの最後の byte で push する**（`write_mask == 0x07`。最後の byte の `shift == 0` 分岐に入る時点で、先の 3 byte が bits 0..2 を立てている）。ここを 0x0F に「直す」と全コマンドが COMMAND_ERROR になる。`src/devices/vdp/vdp.rs` の `vpu_fifo_word_from_a_32bit_store_executes` が回帰を防ぐ。
- 性能（2026-12-03、`--cpu cached`、120 フレーム、64 オブジェクト、立方体 12 三角形、2 軸回転の行列合成）: 227 VSync（31.7 fps）、`missed=107`、`max_gap=2`。1 フレーム 2 VSync が平均で、30 fps の条件を満たす。行列合成を 1 回に減らせば 60 fps に近づく余地がある。
- 画面の確認は `--dump-framebuffer`（PPM）で行う。`cge3d ... hold` はストリームを開いたままなので、終了時に testbench が VPU status のエラー（0x38）と「非黒画素がある」ことを検査する。`missed` は 120 フレームで 107 程度なので、テストは `<= frames`（平均 30 fps 以上）で見る。
- 検証: `python -m unittest discover -s foundation/tests/vpu -v`（`FND_MM=nommu` も）、`python -m unittest discover -s foundation/tests/rust -k cge_3d -v`、`cd sdk/rust/cge && cargo test`、`cargo test --lib devices::vpu`。
