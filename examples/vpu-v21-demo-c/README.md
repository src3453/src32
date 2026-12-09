# VPU v2.1 機能デモ（ベアメタル C）

`doc/spec_VPU.md` §11 の v2.1 追加機能を、1 画面で確認できる C ゲストです。シェーダは `shaders/` の vpuasm 形式で、ビルド時に C の初期化子へ変換して取り込みます。

毎フレーム 3 パスを描き、カラー出力はすべて `SET_STATE` 7 = **RGB888**（§2.1.1）です。

| パス | 使う機能 | 見どころ |
|---|---|---|
| 背景 `sky.vsh` / `sky.fsh` | packed FP16（§11.12） | 天頂色と地平色を `PKH` で 1 レジスタに詰め、`PMAD`/`PMUL` で half のまま補間して `UPH0`/`UPH1` で戻す。太陽のグローは binary32 |
| 円盤 `card.vsh` / `card.fsh` | VS FP16（§11.4）、H フラグ（§11.3）、RGBA16F テクスチャ（§11.6）、8-bit カラー演算（§11.13） | `TEX` で負値と 1 超の値を保持したまま読み、`MUL.h` でトーンマップし、`PK8 → TEX8 → MUL8 → ADD8 → UP8` で 8-bit に落とす。`KIL` で円形に切り抜く |
| パレット帯 `strip.vsh` / `strip.fsh` | TEX8 / MUL8 / ADD8 / UP8、RGB888 | 8×1 の RGBA8888 パレットを最近傍で引き、`MUL8` で着色して `ADD8` で持ち上げる。RGB888 なので 8-bit の値がそのままフレームバッファに届く |

## 設計上の注意

- **マスク付き書き込みは同じ成分を読む。** `mov o0.zw, c0` は `c0.z`/`c0.w` を書きます（`c0.x`/`c0.y` ではありません）。クリップ座標の z/w を定数で与えるときは、定数の z/w 成分に値（0.99, 1）を置きます。
- **LLVM ツールチェーンは浮動小数点演算を持たない。** CPU は固定小数点で計算し、`q(v, shift)` で binary32 のビット列にして VPU へ送ります。シェーダ内の half と packed half の定数はホスト側でビット列として埋め込みます（例: `0xBC00BC00` = `-1.0` の half 2 個）。
- **packed FP16 の語は FP16 プログラム精度の丸めを受けない**（§11.12）。このデモの sky は FP32 プログラムのまま packed 命令だけを使うので、語のビット列がそのまま残ります。
- **RGBA16F テクスチャはビルド時に生成**します（`build.py` の `hdr_texture`）。負値と 1 超の値を持つ同心円状のパターンで、`|texel|` により負値のリングも見えます。16×16、1 レベル、バイリニア・CLAMP。
- `card.fsh` は `KIL` の後で `tex`/`tex8` を 2 回使うので、FS のテクスチャ命令上限（8）に収まります。
- 描画順は sky（z=0.99）→ card（z=0.55）→ strip（Z テスト無効）。sky と card は同じ全画面 quad を、strip は別の帯 quad を使います。カラー面は A/B の 2 枚でダブルバッファし、VSync 後に `DISPLAY_BASE` を切り替えます（§5.3）。
- 8-bit パレット帯の期待値は `MUL8` の定義 `mul8(a,b) = ((a·b+128) + ((a·b+128)>>8))>>8` から計算できます。RGB555 では 189 や 210 のような値が量子化されるため、この一致が RGB888 の確認になります。

## ビルドと実行

リポジトリルートから。Clang が必要です（`CLANG` 環境変数か `--clang`）。

```sh
python examples/vpu-v21-demo-c/build.py --clang "C:/Program Files/LLVM/bin/clang.exe"
src32_testbench target/vpu-v21-demo/vpu_v21_demo.wax --allow-running --frames 30 --dump-framebuffer frame.ppm
cargo run --release --bin cpt32 -- target/vpu-v21-demo/vpu_v21_demo.wax
```

どちらの実行方法も、BIOS のない `config.yaml` のディレクトリ（または `config.yaml` のないディレクトリ）から起動してください。BIOS があると渡した WAX は実行されません。CAPS に v2.1 のビット（bit6〜11）がない実装では、枠色を変えて停止します。

## 検証

パレット帯の 8 色はフレームバッファ上で厳密に一致します（パレットに対する `MUL8` 210/255、`ADD8` 0）。

```sh
src32_testbench target/vpu-v21-demo/vpu_v21_demo.wax --allow-running --frames 30 \
  --expect-pixel 20:228=0x00BDD2 --expect-pixel 60:228=0x00D281 \
  --expect-pixel 100:228=0x66D200 --expect-pixel 140:228=0xD2BD00 \
  --expect-pixel 180:228=0xD27200 --expect-pixel 220:228=0xD2255B \
  --expect-pixel 260:228=0x943ED2 --expect-pixel 300:228=0x2558D2
```

円盤の回転と太陽の移動は、`--frames 5/15/25` のダンプを並べると確かめられます。VPU の STATUS は 0（BUSY / COMMAND_ERROR / TARGET_ERROR なし）で終わります。
