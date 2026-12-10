# VPU シェーダ ISA VSIv2（分岐・ループ・LDC）

- 正は `doc/spec_VPU.md` §11.14。設計の理由と未決事項は `doc/spec_VPU_VSIv2_proposal.md`。FPGA は未実装で、上限値は仮。
- 版は stage word の bit11:8（0 = VSIv1）。能力は `CAPS` bit12（現行値 `0x1FFF`）。`LIMITS` は VSIv1 の上限のまま。`CAPS` の完全一致を調べるテスト（`tools/vpu/test_vpu_guest.py`）があるので、ビットを足したら直す。
- CPU 経路は 4 レーンの実行マスク（`shader.rs` の `Frame`）。レジスタを書く経路を足すときは `self.active` を必ず通す。`ELSE`/`ENDIF` でマスクを戻すときは `BRK`/`CONT` 済みのレーンを除く（`alive`）。
- WGSL 経路は 1 invocation = 1 レーンで、WGSL の `if`/`for` に直接変換する。無条件の `BRK`/`CONT` は `if (true) { break; }` にして、後続の文を到達可能に保つ。
- 検証（静的な入れ子・最悪実行数）は `shader.rs::decode` と `tools/vpu/vpuasm.py::check` の 2 か所にある。変えるときは両方直す。fixture は `tools/vpu/fixtures/loop.fsh` / `loop.hex`。
- 確認: `cargo test --lib vpu`（GPU がなければ GPU テストは skip）、`python -m unittest discover -s tools/vpu`（ゲストテストは Clang と release の `src32_testbench` が必要）。
- 2026-12-10 は自動モードの権限判定で Issue を作成できなかった。
