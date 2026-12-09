# VPU v2.1 テクスチャ形式拡張の草案

`doc/spec_VPU_v2_1_texture_formats_proposal.md` を新規に書いた（Draft、未実装）。RGBA4444 に加えて RGBA8888 / RGBA16F / RGBA32F を扱う提案。

- **RGBA8888 は v2 に既にある**。`SET_TEXTURE` の `format[3:0]` は 0=RGBA4444、1=RGBA8888 で、`CAPS` bit5 が「VRAM テクスチャと RGBA8888」を表す（`src/devices/vpu/texture.rs` の `Format`、`sdk/cpt32/include/cpt32/vpu.h`）。新規なのは 2=RGBA16F と 3=RGBA32F だけ。v1 の `TEXTURE_UPLOAD` は RGBA4444 専用のまま。
- **CAPS のビットは v2.1 の 3 提案で共有している**。bit6 = RGB888 出力、bit7〜9 = 低精度演算（H / packed FP16 / 8-bit 色）、bit10〜11 = RGBA16F / RGBA32F テクスチャ。全部採用すると `0x3F | 0x40 | 0x380 | 0xC00 = 0xFFF`。新しい提案を足すときはここを確認する。
- **既存形式のフィルタは整数のまま残す**。8-bit のバイリニアは `(c00(256−a)(256−b) + … + 32768) >> 16` の整数式で、同じ重みを binary32 で書き直すと丸めが変わり、既存ゲストの画素値が 1 LSB ずれる。形式 0/1 は整数、2/3 は §11.4 の binary32 経路に分ける。
- **実装上の障壁**: `Texture::texel` は `[u32; 4]`（RGBA8）を返し、`sample_quad` は `[f32; LANES]` へ `c / 255` して返す。形式 2/3 は binary32 のテクセルを返す経路が要る。WGSL バックエンドは `Texture::rgba8()` で 8-bit へ落として `rgba8unorm` にアップロードするため、HDR 値が失われる（`rgba32float` はフィルタ可能でないので手動フィルタか `textureLoad`）。
- **half のデコード**は §11.4 の FP16 丸めに合わせ、指数部 0（subnormal）を同符号の 0 にする。全 65536 通りをテストする。

検証: 今回は仕様文書のみなのでビルド不要。実装時の focused check は `cargo test --lib vpu`、`python -m unittest discover -s tools/vpu -p "test_*.py"`、`python -m unittest discover -s foundation/tests/vpu`。
