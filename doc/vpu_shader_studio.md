# VPU Shader Studio

VPU v2 のプログラマブルシェーダーを、絵を見ながら書くためのホスト用 GUI ツールです。ソースは GLSL ES 1.00（Foundation の libgl と同じコンパイラ）か、VSIv1／VSIv2 のアセンブリで書きます。描画はエミュレータの VPU がそのまま行うので、ゲストで `DRAW_V2` を使ったときと同じ画素になります。

```sh
cargo run --release --features vpu-studio --bin vpu_studio
cargo run --release --features vpu-studio --bin vpu_studio -- examples/vpu-studio/pbr.yaml
```

`vpu-studio` feature は libgl の GLSL コンパイラ（C）をホスト向けにビルドするので、ホストの C コンパイラ（Windows なら Visual Studio Build Tools）が必要です。

## 画面

- **左: ソース。** `Vertex`／`Fragment` と `GLSL`／`VSI ASM` を切り替えて書きます。書いたそばからコンパイルします。エラーの行は赤くなり、下の一覧を押すとその行へ移ります。エラーの間は、最後にコンパイルできた絵とアセンブリが残ります。
- **中央: アセンブリ。** コンパイラが出した命令と、命令が読む定数の名前、命令数と上限を表示します。`Copy` はアセンブリをソースの形でコピーし、`Edit as ASM` は ASM のソースへ移して続きを書けるようにします。GLSL のソースは残ります。
- **右: 絵と入力。** 左ドラッグでカメラ、右ドラッグで光源を回し、ホイールで距離を変えます。下の行は VPU の見積もりサイクル数（[spec_gpu_timing](spec_gpu_timing.md)）と、48 MHz で描ける毎秒のフレーム数、ホストでの描画時間です。`GPU` は WGSL 経路で描きます。画素は基準の CPU 経路と完全には一致しません。

右下のタブ:

- `Uniforms`: 各 uniform に、行列・時刻・カメラなどの供給値か、自分で決めた値を割り当てます。
- `Textures`: 4 つのサンプラの画像（組み込みの模様か PNG）、wrap、filter を選びます。
- `Mesh & state`: メッシュ（球、立方体、トーラス、結び目、円柱、平面、全画面の四角形、OBJ ファイル）、解像度、カリング、深度、ブレンドを選びます。
- `View`: カメラ、光源、自動回転を数値で決めます。

窓へのドロップ: `.yaml` はプロジェクト、`.obj` はメッシュ、`.png` は `Textures` で選んだユニット、`.vert`／`.frag`／`.glsl` は GLSL、`.vsh`／`.fsh` は ASM として読みます。`Ctrl+S` で保存、`Ctrl+O` で開きます。

## uniform と attribute の名前

名前と型が合う uniform には、次の値が自動で入ります。大文字小文字、`_`、先頭の `u_`／`u` は区別しません。`Uniforms` タブで変更できます。

| 値 | 名前の例 |
|---|---|
| 行列 | `mvp`、`model`、`view`、`projection`、`viewProj`、`modelView`、`normalMatrix`（ワールド空間） |
| 時刻（秒）、フレーム番号 | `time`、`frame` |
| 画面 | `resolution`、`mouse`（左下が原点のピクセル） |
| カメラ位置、光源の方向 | `eye`、`lightDir` |

全一覧は `src/vpu_studio/uniforms.rs` の `SOURCES` です。attribute も名前で決まります（`position`、`normal`、`uv`、`color`、`tangent`。`a_position` や `texcoord0` なども可）。

## ASM の注釈

ASM はレジスタ番号しか持たないので、`;@` で始まるコメントで中身を書きます。アセンブラはコメントとして読み飛ばすため、`tools/vpu/vpuasm.py` にもそのまま渡せます。

```text
;@ c0 mat4t mvp           ; uniform。mat4t は行ごと（dp4 用）、mat4 は列ごと
;@ c4 vec3 tint = 1 0.5 0 ; 初期値つき
;@ c9 = 0 0.5 1 2         ; 定数
;@ s0 albedo              ; サンプラの名前
;@ v2 uv                  ; 頂点の入力（頂点シェーダ）
;@ clip gl                ; 射影行列の深度を GL の -w..w にする（既定は VPU の 0..w）
```

`;@ v` がなければ v0 から順に position、normal、uv、color、tangent が入ります。GLSL の出力には深度を `0..w` へ直す命令が付くので、`Edit as ASM` は `;@ clip gl` も書きます。

## プロジェクトファイル

YAML です（型は `src/vpu_studio/project.rs` の `Project`）。書かない項目は既定値になり、知らない項目はエラーです。OBJ と PNG のパスは、プロジェクトファイルのあるディレクトリから見た相対パスです。見本は `examples/vpu-studio/` にあり、`Examples` メニューの中身と同じものです。

## 窓を開かずに使う

```sh
vpu_studio --render project.yaml out.png 1.5   # 1.5 秒の時点の絵
vpu_studio --asm project.yaml                  # 両ステージのアセンブリ
```

## 構成とテスト

- `src/devices/vpu/asm.rs`: `tools/vpu/vpuasm.py` と同じ出力の Rust 版アセンブラと逆アセンブラ。命令を変えたら両方を直します。
- `src/vpu_studio/`: 画面に依存しない部分。`glsl_shim.c` と `glsl.rs` が `foundation/lib/gl/glsl*.c` を呼びます。
- `src/vpu_studio_ui/`、`src/bin/vpu_studio.rs`: 画面と窓。

```sh
cargo test --features vpu-studio --lib vpu
cargo test --features vpu-studio --bin vpu_studio
```
