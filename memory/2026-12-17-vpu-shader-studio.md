# VPU Shader Studio（ホスト GUI）

- 使い方と構成は `doc/vpu_shader_studio.md`。feature `vpu-studio` が必要で、既定のビルドには含まれない（ホストの C コンパイラで libgl の GLSL コンパイラをビルドするため）。
- `src/vpu_studio/glsl.rs` は `foundation/lib/gl/glsl.h` の `glsl_program` を `repr(C)` で写している。C 側の構造体を変えたら両方を直す。大きさの違いは shim の検査で分かるが、同じ大きさの並べ替えは分からない。
- `src/devices/vpu/asm.rs` は `tools/vpu/vpuasm.py` の移植。命令を足したら両方を直す。テストは `tools/vpu/fixtures` との一致と全命令の往復を見る。
- GLSL の頂点シェーダの末尾は GL の `-w..w` の深度を VPU の `0..w` へ直す。GLSL と `;@ clip gl` の ASM には GL の射影行列を、ほかの ASM には VPU の射影行列を渡す。取り違えると手前が欠けるか、深度の精度が落ちる。
- エディタは imgui の `InputTextMultiline` の文字を透明にし、同じ位置に色付きの文字を自前で描いている。入力欄は本文と同じ大きさにし、外側の child window をスクロールさせる。入力欄自身にスクロールさせると文字がずれる。caret も文字色で描かれるので自前で描く。
- imgui-rs の `get_window_draw_list()` は同時に 1 個だけで、2 個目は panic する。変数に持ったまま、描画リストを使う関数を呼ばない。
- `imgui-winit-support` 0.13 は IME の確定文字列を扱わない。`WindowEvent::Ime(Commit)` を自分で `add_input_character` へ渡す。
- `src/cge/png.rs` の `encode_rgba` は CRC に 0 を書いていて、一般のビューアで開けなかった。正しい CRC を書くように直した。
- 窓の確認は、`PostMessage` で窓だけに入力を送り、`PrintWindow`（フラグ 3）で撮るとユーザーのマウスを奪わない。winit は文字を `WM_KEYDOWN` から作るので、`WM_CHAR` だけ送っても入らない。
- 検証: `cargo test --features vpu-studio --lib vpu`、`cargo test --features vpu-studio --bin vpu_studio`。`every_example_draws_a_picture` が見本を全部描く。
