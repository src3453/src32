# VPU (Vector Processing Unit) 仕様

## 1. 概要

VPUは、CPT32の3Dグラフィックス処理を行う固定機能パイプライン型の描画デバイスである。CPUは頂点・行列・描画状態をメモリに用意し、コマンドFIFOへの直接投入、またはメインRAM上のコマンド列をDMA実行させる。VPUは三角形プリミティブを座標変換、クリッピング、ラスタライズし、カラー結果とZバッファを生成する。カラー結果はVDPの選択したGPへの描画供給元であり、最終表示画素への直接合成は行わない。

本仕様はVPUのソフトウェア可視動作を定義する。実装内部の並列度やクロック数は規定しない。数値形式、コマンド形式、初期描画機能をここで固定し、未定義の拡張機能は予約扱いとする。

## 1.1 エミュレータ実装方針

エミュレータ上のVPUは、CPUやDMAから受け取ったコマンド列を順番に解釈して処理するインタプリタ方式で実装する。描画はCPU上のソフトウェア実装（`src/devices/vpu/`）で、VRAMのバイト列へ直接描く。`wgpu`は表示合成（`src/render.rs`）と、下記の任意のGPU経路にだけ使う。ホストGPUのAPIをゲストから直接利用することはできない。

任意の近似経路として、v2のVS・FSをWGSLへ変換してcompute shaderで実行する実装（`src/devices/vpu/wgsl.rs`、`config.yaml` の `vpu.gpu: true` または `CPT32_VPU_GPU=1` で有効）がある。これはビット一致を保証せず、既定では無効で、利用できない場合はソフトウェア実装へフォールバックする。本章の数値規則とラスタライズ規則の正は、引き続きソフトウェア実装とFPGAである。

VPU v2（§11）からは、v1コマンドを含むすべての三角形が§11の共通パイプライン（クリッピング、ラスタライズ規則、シェーダ、深度、ブレンド）を通る。数値規則（§11.4）とラスタライズ規則（§11.7）はFPGA実装とビット単位で一致させる契約であり、エミュレータの参照実装（`fmath.rs`、`shader.rs`、`pipeline.rs`、`texture.rs`）はこの規則の実装である。

## 2. システム上の位置付け

| 項目 | 仕様 |
|---|---|
| MMIO領域 | `0x80030000`–`0x8003FFFF` (64 KiB) |
| 入力 | 32-bit address space上のコマンド列、頂点データ、FIFO登録テクスチャ |
| 描画先 | VRAM (`0x10000000`から実装容量分、8〜128 MiB)。カラー/ZターゲットはVRAM内。 |
| 標準画面 | 320×240 pixels（`RESOLUTION`=0、reset値）、640×480 pixels（`RESOLUTION`=1） |
| コマンド投入 | MMIO FIFO またはメインRAMからのDMA実行 |
| バイト順 | 32-bitレジスタおよびコマンドはビッグエンディアン |

### 2.1 フレームバッファ色形式

VPUのカラー出力はリセット時にRGB555とする。各画素のR/G/Bをそれぞれ5-bit（0～31）に量子化し、VDPへ渡す際に8-bitへ展開する。量子化には画面座標に固定した4×4 Bayer行列を使い、5-bit境界付近の色を隣接するレベルへ分散して階調を補う。行列は次の通りで、座標は左上を(0,0)とし、画面全体で繰り返す。

```text
 0  8  2 10
12  4 14  6
 3 11  1  9
15  7 13  5
```

アルファ値と深度値はこの量子化の対象外とする。したがって透明度付きテクスチャも、RGBのみRGB555相当で出力される。

### 2.1.1 カラー出力の精度（v2.1）

`SET_STATE` 7（§6.3）でカラー出力の精度を選ぶ。0=RGB555（リセット値）は上の量子化とBayerディザを行い、1=RGB888は量子化もディザもせず§11.9の8-bit結果をそのまま書く。アルファと書き込みマスクは両モードで同じで、`CLEAR`のcolor clearも同じ精度を通る。`SOFT_RESET`と`RESOLUTION`の変更は0へ戻す。

ブレンドのdstはカラーターゲットの現在の8-bit値で、モードによらずメモリの値をそのまま使う。RGB888のターゲットへRGB555モードで描くと書いた画素だけが量子化されるため、1つのターゲットに2つのモードを混ぜる使い方は推奨しない。VDPは`DISPLAY_BASE`のRGBA8888面をそのまま読み、再量子化しない。RGB888で描いた面はそのまま24-bit色で表示される。

VPUのカラーターゲットとZターゲットはVPUコマンドで指定する。出力GPはVPUの表示状態で指定する。VDPはVPUのカラー出力をそのGPの他の供給元と合成し、GP番号に従い最終合成する。GP間の順序、alpha合成、表示タイミングは[VDP仕様](spec_VDP.md)に従う。VPUは表示タイミングを制御しない。

## 3. 固定パイプライン

v1コマンドの処理順序は次の通りとする。v2では3〜6を組み込みの頂点処理（§11.10）、7以降を§11の共通パイプラインが行う。

1. 頂点属性の読み込み
2. モデル、ビュー、射影行列による座標変換
3. ビュー空間でのライティング（Phong時）
4. クリッピング
5. 透視除算およびビューポート変換
6. 背面カリング（設定時）
7. 三角形ラスタライズと深度補間
8. Zテスト
9. シェーディング（Gouraud補間、またはPhong per-pixel）
10. カラー書き込みと、設定時のZ書き込み

### 3.1 座標と数値形式

- 行列は4×4、32-bit IEEE 754 binary32浮動小数点数、行優先メモリ配置とする。
- 頂点位置はモデル座標の `(x,y,z,1)`。法線は `(x,y,z)` とする。
- 変換は列ベクトル規約 `clip = Projection × View × Model × position` とする。
- NDC可視範囲は `-w ≤ x ≤ w`, `-w ≤ y ≤ w`, `0 ≤ z ≤ w` とする。透視除算後の深度範囲は `[0,1]`。
- ビューポートの左上を `(x,y)`、幅・高さを `(width,height)` とし、画面Yは下向きに増加する。ビューポートは現在のターゲット（§5）の幅・高さで、既定ターゲットでは`RESOLUTION`の320×240または640×480となる。
- 画面外へはみ出す三角形をクリップする。頂点ごとの単純な棄却は行わない。

### 3.2 プリミティブ

初版で描画可能なプリミティブは三角形のみとする。実装済みFIFOコマンドでは独立した三角形を描画できる。線、点、四角形は予約扱いとする。テクスチャ付き三角形は6.6節で規定する。

## 4. シェーディングと深度

### 4.1 Gouraud

頂点ごとに ambient + diffuse + specular の固定機能ライティングを計算し、カラーを三角形内で補間する。ライティング無効時は頂点カラーをそのまま使用する。補間は透視補正付きとする。

### 4.2 Phong

法線および位置を透視補正付きでピクセルごとに補間し、ピクセル単位で固定機能ライティングを計算する。Phongモードでは入力法線を必須とする。法線は補間後に正規化する。

### 4.3 固定機能ライティング

- 最大4個の方向光源および1個の環境光をサポートする。
- 各光源は有効フラグ、方向、RGB色、ambient/diffuse/specular係数を持つ。
- 材質はambient/diffuse/specular RGB係数およびshininess値を持つ。
- RGB値と係数は有限のbinary32値として扱い、最終カラーを0～1にクランプして8-bit RGBAへ変換する。
- 点光源、フォグ、アルファブレンディングは初版対象外。

### 4.4 Zバッファ

- Z値はVRAM内の32-bit binary32配列とする。1ピクセルにつき4バイト。
- Z比較関数は `NEVER`(0), `LESS`(1), `LEQUAL`(2), `EQUAL`(3), `GEQUAL`(4), `GREATER`(5), `ALWAYS`(6) をサポートする（括弧内はSET_STATEの値）。Zテスト無効時はすべての画素が通る。Z書き込みはテストを通った画素にだけ行う。
- ZテストとZ書き込みは独立して有効化できる。標準状態はテスト有効、`LESS`、書き込み有効。
- `CLEAR`コマンドで指定した深度値を範囲内の全ピクセルへ書く。標準クリア値は`1.0`。

## 5. VRAMターゲット

描画ターゲットはVRAM上に配置し、`SET_TARGET`でベースアドレス、幅、高さ、行strideを指定する。ベースアドレスはVRAM先頭（`0x10000000`）からのbyte offsetである。初版のカラー形式はRGBA8888、Z形式は32-bit floatのみとする。カラーターゲットのRGBAはstraight alphaとし、VDP GP供給元として解釈する。A=0は透明である。ベースアドレスは4の倍数、`stride`はバイト単位で`width * 4`以上かつ4の倍数とする。

```text
pixel_address = base + y * stride + x * 4
```

各ピクセルのバイト配置はメモリ上でR, G, B, Aの順、Zはbig-endianの32-bit語とする。CPUとDMACは両ターゲットを通常のVRAMとして読み書きできる。フレームバッファとZバッファの領域は重複させてはならない。幅か高さが0、整列やstrideの違反、VRAM外に出る範囲、重複のある`SET_TARGET`はTARGET_ERRORを立てて無視し、直前のターゲットを保つ。

### 5.1 既定のターゲット

リセット時と`RESOLUTION`の変更時には、次の既定ターゲットになり、`DISPLAY_BASE`も`0x400000`に戻る。幅・高さは`RESOLUTION`、strideは両方とも`width * 4`である。

| 面 | VRAM offset | 大きさ（320×240 / 640×480） | 末尾（640×480、排他的） |
|---|---|---|---|
| カラー | `0x400000` | 300 KiB / 1200 KiB | `0x52C000` |
| Z | `0x52C000` | 300 KiB / 1200 KiB | `0x658000` |

先頭4 MiBはVDPのビットマップ、PCG、SGCのSATなどが使うため、既定ターゲットは4 MiB以降に置く。SGCの既定の描画面（`0x658000`〜、[SGC仕様](spec_SGC.md)）とも重ならない。

### 5.2 表示

VDPへ供給するのは`DISPLAY_BASE`から始まる`RESOLUTION`の解像度のRGBA8888面で、strideは`width * 4`固定である。画面座標`(x, y)`に`DISPLAY_BASE + (y * width + x) * 4`の画素を出す。描画先を変える`SET_TARGET`は表示を変えず、`DISPLAY_BASE`は描画先を変えない。VPUが描画していない間も、CPUが表示中の面へ書いた内容は表示される。描いた内容をそのまま表示する面は、幅が画面と同じで`color stride`が`width * 4`のターゲットでなければならない。

`DISPLAY_BASE`はVRAM先頭からのbyte offsetで、32-bit書き込み（byte単位の場合は最下位byteの書き込み）で確定し、直ちに反映する。4の倍数でないか面がVRAMに収まらない値はTARGET_ERRORを立てて無視し、直前の値を保つ。

### 5.3 ダブルバッファ

reset時は描画先と表示元がどちらも`0x400000`で、ダブルバッファではない。使う場合は2枚のカラー面AとBを用意し、次を繰り返す（A表示中の例）。

1. `SET_TARGET`でカラー面をBにして描画する。
2. FIFOの完了（BUSY解除）を待つ。
3. VSync（IRQ0）の直後に`DISPLAY_BASE`へBを書く。
4. 以後はAを描画先にする。

Z面は表示しないので1枚でよい。2枚目のカラー面の番地はソフトウェアが決める。最低容量の8 MiBでは、既定の面より後ろの`0x784000`〜`0x7FFFFF`（496 KiB）に320×240の面が1枚入る。640×480の面（1200 KiB）や、VPUとSGCの両方の2枚目が必要な場合は、使っていないVRAMの領域を選ぶか容量を増やす。VBlankでのラッチはしない。

## 6. コマンド投入

コマンドストリームは32-bitワード列で、すべてビッグエンディアンとする。各コマンドは先頭ワードの上位8-bit opcode、下位24-bit payload word数で長さを示し、その後にpayloadを置く。長さには先頭ワードを含めない。未知opcode、長さ不足、範囲外メモリアクセスはコマンドエラーとし、そのコマンドを破棄する。エラー後は次のコマンド境界から処理を継続する。

### 6.1 FIFO方式

CPUはFIFO_DATAレジスタへコマンドワードを順番に書き込む。FIFO満杯時の書き込みは受理せず、OVERFLOWを記録する。STATUSで空きワード数を確認できる。FIFOは書き込み順に実行する。

### 6.2 DMA方式

CPUはDMACチャネルを使い、Main RAM上のコマンド列をVPU `FIFO_DATA` (`0x8003002C`)へ転送できる。32-bit転送幅、source increment、destination fixedを設定し、転送byte数は4-byte境界とする。DMA転送完了後にVPU側のコマンド実行も完了している。VPU FIFOをDMA転送先として許可する例外はBMC/DMAC仕様を参照する。

FIFO入力とDMA実行は同時に開始できない。BUSY中の異なる投入経路からの書き込みは受理せず、BUSYエラーとする。

### 6.3 初版コマンド

| Opcode | 名称 | Payload |
|---:|---|---|
| `0x01` | SET_STATE | 描画状態IDと値。後述の状態項目を更新 |
| `0x02` | SET_MATRIX | matrix ID (MODEL/VIEW/PROJECTION) と16個のbinary32値 |
| `0x03` | SET_TARGET | color base, Z base, width, height, color stride, Z stride |
| `0x04` | CLEAR | flags, RGBA8888 color, binary32 depth |
| `0x10` | DRAW_TRIANGLES | vertex address, vertex count, topology, vertex format |
| `0x11` | DRAW_INDEXED | vertex address, index address, index count, topology, vertex format |
| `0x12` | DRAW_FLAT_TRIANGLE | three screen-space XYZ vertices, packed RGB, diffuse intensity |
| `0x14` | DRAW_TL_TRIANGLE | 3 vertices, each POSITION(float3) and packed RGBA8 color |
| `0x15` | SET_LIGHT | light index, enabled, ambient/diffuse/specular/emission RGB, position XYZ |
| `0x16` | DRAW_TL_LIT_TRIANGLE | 3 vertices, each POSITION(float3), NORMAL(float3), packed RGBA8 color |
| `0x17` | TEXTURE_UPLOAD | texture ID, width, height, packed RGBA4444 texels |
| `0x18` | DRAW_TEXTURED_TRIANGLE | texture ID, shading mode, 3 vertices with POSITION(float3), UV(float2), packed RGBA8 color |
| `0x19` | DRAW_TEXTURED_LIT_TRIANGLE | texture ID, shading mode, 3 vertices with POSITION(float3), NORMAL(float3), UV(float2), packed RGBA8 color |
| `0x1A` | MODEL_UPLOAD | model ID, triangle count, then triangle records (texture ID + 27 vertex words) |
| `0x1B` | DRAW_MODEL | model ID, shading mode |
| `0x00` | END | payloadなし。FIFO投入バッチの終端 |
| `0x7F` | NOP | 任意 |

頂点アドレスはシステム物理アドレスとする。頂点数・インデックス数は三角形構成可能な数でなければならない。頂点フォーマットはPOSITION (3×f32) 必須、COLOR (RGBA8または4×f32)、NORMAL (3×f32) 任意属性の組み合わせとする。属性はこの順で配置し、COLORはRGBA8を既定とする。インデックスはunsigned 16-bitで、ビッグエンディアンとする。`DRAW_TRIANGLES`と`DRAW_INDEXED`は未実装でコマンドエラーとなる（v2の`DRAW_V2`、§11.5を使う）。SET_STATEの状態IDは、`0`=シェーディング方式 (0 flat, 1 Gouraud。§6.5)、`1`=ライティング有効、`2`=カリング方式 (0 無効, 1 背面除去。表面はNDCで反時計回り)、`3`=Zテスト有効、`4`=Z比較関数（§4.4の値）、`5`=Z書き込み有効、`6`=RGBA書き込みマスク (bit0 R, bit1 G, bit2 B, bit3 A)、`7`=カラー出力の精度 (0=RGB555、1=RGB888。§2.1.1) とする。範囲外のIDと値はコマンドエラーとし、状態を変えない。これらの状態は後続の描画コマンド（v1とv2）に適用する。

SET_STATEはpayload 2ワード（状態ID、値）、SET_MATRIXは17ワード（行列ID、16要素を行優先で格納）、SET_TARGETは6ワード（カラー基底、Z基底、幅、高さ、カラーstride、Z stride）、CLEARは3ワード（flags bit0 color clear / bit1 Z clear、RGBA8888、depth）とする。DRAW_TRIANGLESは4ワード、DRAW_INDEXEDは5ワードで、各々のpayload順は表に記載した順とする。vertex format wordはbit0=COLOR有効、bit1=COLORを4×f32形式、bit2=NORMAL有効とする。位置と法線はbinary32、RGBA8カラーは1ワード内の上位バイトからR,G,B,Aとする。ENDはpayloadなしで、FIFOの1バッチを完了させる。DMAでは指定バイト長末尾がバッチ終端となり、ENDを含めてもよい。

### 6.4 軽量フラット三角形コマンド

`DRAW_FLAT_TRIANGLE` (`0x12`) は、ソフトウェアで変換・投影済みの頂点を送る最小構成の描画コマンドである。payloadは11ワードで、`x0,y0,z0,x1,y1,z1,x2,y2,z2,RGB,intensity` の順とする。頂点座標と深度は符号付き整数、`RGB`は下位24-bitの`0xRRGGBB`、`intensity`は0～255とする。各画素の色は三頂点で一定とし、各RGB成分に`intensity / 255`を乗算する。覆う画素は§11.7の規則（画素中心、top-left rule）で決め、頂点座標は整数画素なので`x * 16`をサブピクセル座標とする。深度は三角形内で線形補間し（画素中心のエッジ関数値`e0..e2`と面積`A`から`(e0*z0 + e1*z1 + e2*z2) / A`、0方向への切り捨て）、値が小さい画素を手前としてZテスト・更新する。色は`SET_STATE`の書き込みマスクと`SET_BLEND`（§11.9）を通る。このコマンドはZ面の語を符号付き32-bit整数として比較・書き込みする。`CLEAR`が書くbinary32の1.0は整数では1065353216なので、これより小さい深度がクリア直後のテストを通る。テクスチャ、透視補正、クリッピング、カリング、`SET_STATE`のZ設定の適用は行わず、描画ターゲットの範囲との交差部分のみラスタライズする。このコマンドはFIFO経由のデモ向けであり、アドレス指定頂点形式とは独立している。

### 6.5 最小変換・クリッピング・シェーディング経路

エミュレータの最小T&L経路では、`SET_MATRIX` (`0x02`) でMODEL、VIEW、PROJECTION行列をそれぞれ設定し、`DRAW_TL_TRIANGLE` (`0x14`) で未変換頂点を投入する。行列はIEEE 754 binary32、行優先で、変換は列ベクトル規約 `clip = Projection × View × Model × position` とする。行列IDは0=MODEL、1=VIEW、2=PROJECTION。

`SET_STATE` (`0x01`) のpayloadは状態IDと値の2語である。状態ID 0はシェーディング方式（0=flat、1=Gouraud）、状態ID 1は固定機能ライティング（0=無効、1=有効）を選ぶ。flatは三角形の一定色を使い、Gouraudは頂点色を透視補正付きで補間する。`DRAW_TL_TRIANGLE` (`0x14`) のpayloadは12語で、各頂点につき位置x/y/zのbinary32を3語、その後にRGBA8を上位バイトから格納した1語を並べる。この旧コマンドはライティングを行わない。

ライトは最大8個で、`SET_LIGHT` (`0x15`) のpayloadは17語である。語順は `light_index, enabled, ambient_r, ambient_g, ambient_b, diffuse_r, diffuse_g, diffuse_b, specular_r, specular_g, specular_b, emission_r, emission_g, emission_b, position_x, position_y, position_z`。色成分と位置はIEEE 754 binary32、enabledは0または1、indexは0～7とする。ライト位置はVIEW座標系で指定する。頂点カラーがマテリアルの拡散色とアルファ値になる。Ambientは頂点カラーとの積、DiffuseはLambert項、Specularはshininess 16固定のBlinn-Phong項として計算し、Emissionはライトごとの一定RGB加算として扱う。各ライトの寄与を合計して画素出力時に0～1へクランプする。距離減衰やスポットライトはない。

`DRAW_TL_LIT_TRIANGLE` (`0x16`) は法線付きT&L三角形で、payloadは21語、各頂点につき `POSITION.x/y/z`、`NORMAL.x/y/z` のbinary32各3語とRGBA8 1語をこの順で格納する。位置と法線はMODEL座標系で入力し、法線はVIEW×MODELの逆転置3×3行列で変換して正規化する。ライティングが無効なら頂点カラーをそのまま使う。有効時、Gouraudはライティング後の頂点色を補間する。flatは3頂点法線の平均と第0頂点のVIEW位置で1回照明計算し、三角形全体に同じ色を使う。隣接三角形で同じflat照明を得るには、第0頂点と法線を共通にする。法線付きコマンドには非特異なVIEW×MODEL上3×3行列が必要となる。

### 6.6 テクスチャ登録とテクスチャ付き三角形

テクスチャ形式はRGBA4444のみとし、幅・高さは各1～1024、行は上から下、画素は左から右に詰める。画素のbyte0は`R<<4 | G`、byte1は`B<<4 | A`。各ニブルを`n * 17`として8-bitへ展開する。テクスチャはIDで参照し、画素データは`TEXTURE_UPLOAD`でVPUにコピーする。

`TEXTURE_UPLOAD` (`0x17`) のpayload長は `3 + ceil(width*height/2)` ワード。語順は `id, width, height, packed_texels...`。各データワードの上位16-bitが先の画素、下位16-bitが次の画素で、各16-bit値は`R:G:B:A`の順に4-bitずつ格納する。画素数が奇数の場合、最後の下位16-bitは無視する。同じIDへの再登録は既存テクスチャを置き換える。最大コマンド長は`3 + 1024*1024/2` payloadワード。寸法、長さが不正な登録はコマンドエラーとし、既存登録を保持する。

`DRAW_TEXTURED_TRIANGLE` (`0x18`) のpayloadは20ワードで、`texture_id, shading_mode`に続き、3頂点それぞれの`POSITION.x/y/z` binary32、`u/v` binary32、RGBA8カラー1ワードの順。shading_modeは0=NONE、1=FLAT、2=GOURAUD。位置・UVは有限値でなければならず、未知ID、不正モード、非有限値はコマンドエラーとなり描画しない。変換・クリッピングは通常のT&L経路に従う。UVと色は§11.8の規則で透視補正付きで補間する（初版のアフィン補間はv2で廃止）。サンプル位置の`floor(u*width), floor(v*height)`を各々テクスチャ境界へクランプする（Clamp-to-edge、最近傍。§11.6のサンプラ設定`NEAREST_CLAMP`）。

`DRAW_TEXTURED_LIT_TRIANGLE` (`0x19`) は同じテクスチャ描画に頂点法線を加える。payloadは29ワードで、`texture_id, shading_mode`に続き、3頂点それぞれの`POSITION.xyz, NORMAL.xyz, UV.uv`（binary32）とRGBA8カラー1ワードを格納する。位置と法線はMODEL座標系で入力し、法線はVIEW×MODELの逆転置3×3行列で変換して正規化する。FLATは幾何法線で頂点0を照明し、GOURAUDは各頂点法線で照明した色を画面空間で補間する。NONEでは照明せず、テクスチャ色を使う。UV・カラー・クリッピング動作は`0x18`と同じ。

`MODEL_UPLOAD` (`0x1A`) は三角形データをVPU内にキャッシュする。payloadは`model_id, triangle_count`に続き、各三角形につき`texture_id`と`0x19`の頂点データ27ワードを格納する。payload長は`2 + triangle_count × 28`ワードで、同じmodel IDへの登録は置き換えとなる。キャッシュはVPUリセットまで保持する。

`DRAW_MODEL` (`0x1B`) はキャッシュ済みモデルを現在の行列、ライト、テクスチャ状態で再描画する。payloadは`model_id, shading_mode`。初回登録後は視点行列とモデル描画命令だけを送り、三角形データの再送を省ける。未登録IDまたは範囲外のshading modeはコマンドエラーとなる。

NONEはテクスチャRGBAをそのまま出力する。FLATはコマンド頂点0のRGBAを三角形全体に用い、GOURAUDは頂点RGBAを補間する。SET_STATEでライティングが有効なら、三角形の幾何法線（`0x19`のGOURAUDは頂点法線）を求め、FLATは頂点0のVIEW位置、GOURAUDは各頂点のVIEW位置で既存固定機能ライトを評価してから色を補間する。NONEではライティングを適用しない。FLAT/GOURAUDはテクスチャと頂点色の積を組み込みFS（§11.10）で計算し、§11.9のカラー出力（ブレンド、RGB555/RGB888、書き込みマスク）を通る。

T&L経路はクリップ空間で6面（`-w≤x≤w`, `-w≤y≤w`, `0≤z≤w`）に対してポリゴンをクリップし、生成頂点の色・UVも補間する。残ったポリゴンは画面座標へ変換され、深度テスト付きで塗りつぶす。クリッピング以降はv2と共通（§11.7〜11.9）。

## 7. MMIOレジスタ

レジスタはベース `0x80030000` からのオフセットで示す。レジスタは32-bit、4バイト境界とし、バイト単位アクセスは許可するが、FIFO_DATAへのコマンド投入は32-bit書き込みのみ有効。未定義領域は読み出し`0`、書き込み無視とする。

| Offset | Register | Access | 説明 |
|---:|---|:---:|---|
| `0x0000` | ID | R | VPU識別値 `0x56505531` ("VPU1") |
| `0x0004` | STATUS | R/W1C | bit0 BUSY, bit1 FIFO_FULL, bit2 DONE, bit3 COMMAND_ERROR, bit4 TARGET_ERROR, bit5 FIFO_OVERFLOW |
| `0x0008` | CONTROL | RW | bit0 IRQ_ENABLE, bit1 FIFO_RESET (write-1 pulse), bit2 SOFT_RESET (write-1 pulse) |
| `0x000C` | FIFO_LEVEL | R | FIFO使用中ワード数 |
| `0x0010` | FIFO_CAPACITY | R | FIFO容量（ワード数、実装固定値） |
| `0x0014` | OUTPUT_GP | RW | VDP出力先GP (0～7、reset値7)。無効値は無視してCOMMAND_ERRORを立てる |
| `0x0018` | RESOLUTION | RW | 0: 320×240（reset値）、1: 640×480。他の値は現在値を維持しCOMMAND_ERRORを立てる |
| `0x001C` | DISPLAY_BASE | RW | 表示するカラー面のVRAM相対byte offset（4の倍数、reset値`0x400000`、§5.2） |
| `0x0020` | CAPS | R | v2の能力（§11.1）。bit0 シェーダ、bit1 ブレンド、bit2 FP16、bit3 バイリニア・ミップマップ、bit4 キューブマップ、bit5 VRAMテクスチャとRGBA8888、bit6 RGB888出力、bit7 HフラグとVSのFP16、bit8 packed FP16、bit9 8-bitカラー演算、bit10 RGBA16Fテクスチャ、bit11 RGBA32Fテクスチャ、bit12 VSIv2（§11.14）。現行値`0x1FFF`。v1の実装は0 |
| `0x0024` | LIMITS | R | `[31:24]` VS命令数/4、`[23:16]` FS命令数/4、`[15:8]` 定数数/8、`[7:0]` サンプラ数。現行値`0x20102004` |
| `0x002C` | FIFO_DATA | W | コマンドFIFOへ1ワード投入 |

DMAはDMACからFIFO_DATAへ転送する。FIFO経由で投入したコマンドは投入順に実行される。

## 8. エラー、同期、リセット

- STATUSの各エラービットとDONEはwrite-1-to-clearとする。BUSYとFIFO_FULLは状態から導出する。
- 描画コマンドは投入順に実行され、後続コマンドは先行する状態変更・描画の完了後に評価される。
- CPUはBUSY解除またはDONEをポーリングして完了を確認できる。
- SOFT_RESETはFIFO、実行状態、描画状態、エラーフラグを初期化し、`RESOLUTION`を0、ターゲットと`DISPLAY_BASE`を既定に戻して、既定のカラー面（320×240）を透明、Z面を1.0にする。それ以外のVRAM、テクスチャ、キャッシュ済みモデル、登録済みシェーダは変更しない。
- リセット後は標準ビューポート(320×240、`RESOLUTION`=0)、行列は単位行列、シェーディング方式0（flat）、ライティング無効・全ライト無効、背面カリング無効、ZテストLESS有効、Z書き込み有効、RGBA書き込み有効、ブレンド無効とする。v2の状態は§11.11のとおり。描画ターゲットは§5.1の既定ターゲットで、`SET_TARGET`を送らなくても描画できる。
- `RESOLUTION`の値を変える書き込みは、ターゲットを新しい解像度の既定ターゲットに、`DISPLAY_BASE`をreset値に戻し、そのカラー面を透明、Z面を1.0にする。別の面を使う場合は、解像度の変更後に`SET_TARGET`を送る。
- エミュレータの`CLEAR`はdepthの値を読まず、Z面へ常に1.0を書く。

## 9. 初版の範囲外

フォグ、ポイント/ライン描画、マルチサンプル、複数同時カラーターゲット、非同期フェンスは規定しない。ブレンディング、シェーダープログラム、ミップマップはv2（§11）で規定する。テクスチャ解放コマンドも未実装であり、再登録で置き換える（SOFT_RESETでは破棄しない）。

## 11. VPU v2/v2.1: プログラマブルパイプライン

v2は頂点処理とフラグメント処理をゲストのプログラム（シェーダ）で置き換えられるようにする。ラスタライザ、Z、ブレンド、量子化は固定機能で、v1コマンドも同じパイプラインを通る（§11.10）。FPGA（Tang Console 138K）とエミュレータが同じ結果を出すことを目的に、数値規則とラスタライズ規則をビット単位で定める。

v2.1はv2に、RGB888出力（§2.1.1）、命令単位のFP16（Hフラグ）とVSのFP16、packed FP16（§11.12）、8-bitカラー演算（§11.13）、RGBA16F/RGBA32Fテクスチャ（§11.6）を加える。既定のRGB555と既存コマンドの意味は変えない。能力は`CAPS`のbit6〜11で判定する。

```
属性 (VRAM) → [VS] → クリップ → 透視除算/ビューポート → カリング → ラスタライズ
   → varying 補間（透視補正）→ [FS]（2×2 quad）→ Z テスト/書込 → ブレンド → RGB555/RGB888 → 書込マスク
```

規定しないもの（分岐とループはVSIv2の§11.14）: メモリへの任意のロード/ストア、ジオメトリ/テッセレーション、compute。

### 11.0 シェーダISAの版（VSIv1）

VPU v2.1時点のシェーダISAを**VSIv1**（VPU Shader ISA v1）と呼ぶ。範囲はレジスタ（§11.2）、命令形式と命令（§11.3、§11.12、§11.13）、数値規則（§11.4）である。ISAの版はVPUの版（v2、v2.1）とは別に数える。VSIv1の中で実装ごとに有無が異なる機能（VSのFP16、Hフラグ、packed FP16、8-bitカラー演算）は、これまでどおり`CAPS`で判定する。VSIv1の番号を返すレジスタはない。

VSIv1に分岐とループはない。**VSIv2**はVSIv1に分岐、ループ、添字付き定数読み出しを加えた版である（§11.14）。ステンシルなどは今後の拡張の候補で、仕様は未定である。

### 11.1 能力の判定

`ID`はv1のまま`VPU1`とし、能力は`CAPS`（§7、`0x0020`）、上限は`LIMITS`（`0x0024`）で判定する。v1のみの実装は両方0を返す。

### 11.2 シェーダのレジスタ

すべてvec4 × binary32。

| バンク | 名前 | VS | FS |
|---:|---|---|---|
| 0 | `v` 入力 | `v0`〜`v15` 頂点属性（§11.5） | `v0` = `(x+0.5, y+0.5, z, 1/w)`、`v1`〜`v8` = varying |
| 1 | `c` 定数 | `c0`〜`c255`（VS用） | `c0`〜`c255`（FS用） |
| 2 | `r` 一時 | `r0`〜`r15` | `r0`〜`r15` |
| 3 | `o` 出力 | `o0` クリップ座標、`o1`〜`o8` varying | `o0` RGBA、`o1.x` 深度 |

- `v0`の`x, y`は画素中心の画面座標、`z`は§11.8で補間した深度、`w`は補間した`1/w`（§11.8の`D`）。
- 一時レジスタと出力レジスタはプログラム開始時に0。VSが書かなかったvaryingは0として補間する。
- 出力は書き込み専用、入力と定数は読み取り専用。

### 11.3 命令

固定長128-bit（4ワード、ビッグエンディアン）。

```text
W0: [31:24] opcode  [23:22] dst bank  [21:14] dst index  [13:10] write mask (x=bit13 … w=bit10)
    [9] saturate    [8:5] sampler (テクスチャ命令のみ)   [4] H  [3:0] 予約(0)
W1..W3: src0..src2
    [31:30] bank  [29:22] index  [21:14] swizzle (x,y,z,w の順に各2bit、0=x … 3=w。恒等は 0x1B)
    [13] negate   [12] abs   [11:0] 予約(0)
```

ソースは読み出し→DAZ（§11.4）→（H=1ならFP16丸め）→`abs`→`negate`の順に適用する。結果はFTZ→`saturate`（`[0,1]`へクランプ、NaNは0）→（H=1またはFP16モードなら§11.4の丸め）→書き込みマスクの順で書く。H=1の命令は、入力がFP16で表せる値なら`ADD`、`MUL`、`MAD`、`DP3`、`DP4`のbinary32中間結果をFP16へ1回丸めた値と同じになる。`RCP`/`RSQ`/`EX2`/`LG2`はHでも§11.4の表を使い結果を丸める。テクスチャ命令のH=1は座標と結果を丸める。Hは`MOV`を含むすべての命令に付けられる（packed FP16と8-bitカラー演算を除く、§11.12–11.13）。

| Op | 名称 | src数 | 意味 |
|---:|---|---:|---|
| `00` | NOP | 0 | |
| `01` | MOV | 1 | `d = s0` |
| `02` | ADD | 2 | `d = s0 + s1` |
| `03` | MUL | 2 | `d = s0 * s1` |
| `04` | MAD | 3 | `d = (s0 * s1) + s2`。積を丸めてから足す（融合しない） |
| `05` | DP3 | 2 | `((x0*x1 + y0*y1) + z0*z1)` を全成分へ |
| `06` | DP4 | 2 | `(((x0*x1 + y0*y1) + z0*z1) + w0*w1)` を全成分へ |
| `07` | MIN | 2 | `s1 < s0` または `s0` がNaNなら `s1`、それ以外は `s0` |
| `08` | MAX | 2 | `s1 > s0` または `s0` がNaNなら `s1`、それ以外は `s0` |
| `09` | SLT | 2 | `s0 < s1 ? 1 : 0`（NaNは0） |
| `0A` | SGE | 2 | `s0 >= s1 ? 1 : 0`（NaNは0） |
| `0B` | CMP | 3 | `s0 < 0 ? s1 : s2`（成分ごと。`-0`とNaNは`s2`） |
| `0C` | FRC | 1 | `s0 - floor(s0)` |
| `0D` | FLR | 1 | `floor(s0)` |
| `0E` | RCP | 1 | `1 / s0.x` を全成分へ（§11.4） |
| `0F` | RSQ | 1 | `1 / sqrt(|s0.x|)` を全成分へ |
| `10` | EX2 | 1 | `2^s0.x` を全成分へ |
| `11` | LG2 | 1 | `log2(|s0.x|)` を全成分へ |
| `20` | TEX | 1 | FSのみ。`d = sample(sampler, s0)`、LODは自動（§11.6） |
| `21` | KIL | 1 | FSのみ。`s0`のいずれかの成分が負なら画素を破棄（dstなし） |
| `22` | TXB | 1 | FSのみ。自動LOD + `s0.w` |
| `23` | TXL | 1 | FSのみ。LOD = `s0.w`（サンプラのバイアスは加えない） |
| `3F` | END | 0 | 省略可。置くなら最後の命令 |

packed FP16（v2.1、§11.12。H=0、VSとFSの両方）:

| Op | 名称 | src数 | 意味 |
|---:|---|---:|---|
| `40` | PMOV | 1 | `d = s0` |
| `41` | PADD | 2 | halfごとに`s0 + s1` |
| `42` | PMUL | 2 | halfごとに`s0 × s1` |
| `43` | PMAD | 3 | 非融合の`s0 × s1 + s2` |
| `44` | PMIN | 2 | halfごとにMIN（§11.3のNaN規則） |
| `45` | PMAX | 2 | halfごとにMAX |
| `46` | PCMP | 3 | halfごとに`s0 < 0 ? s1 : s2`（`-0`とNaNは`s2`） |
| `47` | PSLT | 2 | halfごとに`s0 < s1 ? 1.0 : 0.0`（NaNは0） |
| `48` | PKH | 2 | binary32をhalfへ詰める（§11.12） |
| `49` | UPH0 | 1 | `d = (hi(s0.x), lo(s0.x), hi(s0.y), lo(s0.y))` |
| `4A` | UPH1 | 1 | `d = (hi(s0.z), lo(s0.z), hi(s0.w), lo(s0.w))` |

8-bit固定小数点のカラー演算（v2.1、§11.13。FSのみ、H=0）:

| Op | 名称 | src数 | 意味 |
|---:|---|---:|---|
| `50` | PK8 | 1 | `d = pack(s0.xyzw)`（RGBA8を全語へ複製） |
| `51` | UP8 | 1 | `s0.x`の4 byteを`(R,G,B,A)/255`へ展開 |
| `52` | MUL8 | 2 | byteごとに`mul8(s0, s1)` |
| `53` | ADD8 | 2 | byteごとに`min(255, s0 + s1)` |
| `54` | SUB8 | 2 | byteごとに`max(0, s0 − s1)` |
| `55` | MIN8 | 2 | byteごとに`min(s0, s1)` |
| `56` | MAX8 | 2 | byteごとに`max(s0, s1)` |
| `57` | LRP8 | 3 | `min(255, mul8(s0, s2) + mul8(s1, 255 − s2))` |
| `58` | MAD8 | 3 | `min(255, mul8(s0, s1) + s2)` |
| `59` | SPA8 | 1 | 各語のA byteを4 byteすべてへ複製 |
| `5A` | TEX8 | 1 | `TEX`と同じサンプルをRGBA8のまま返す（§11.13） |

テクスチャ座標は2Dテクスチャで`s0.xy`、キューブマップで`s0.xyz`。

**静的検証**（`SHADER_UPLOAD`。違反は`COMMAND_ERROR`で、既存の登録を保つ）:

- opcodeが表にあり、ステージに許される（テクスチャ命令、`KIL`、8-bitカラー演算はFSのみ。packed FP16は両方）。
- dstは`r`（`r0`〜`r15`）か`o`（VS `o0`〜`o8`、FS `o0`〜`o1`）。dstを持たない命令（NOP、KIL、END）は`W0[23:5]`が0。8-bitカラー演算のdstは`r`のみ（`UP8`だけ`o`も可）。packed FP16のdstも`r`のみ（`UPH0`/`UPH1`だけ`o`も可）。
- srcは`v`（VS `v0`〜`v15`、FS `v0`〜`v8`）、`c`、`r`。使わないsrcのワードは0。
- 予約ビットが0。`H`は`W0[4]`で、packed FP16と8-bitカラー演算では0。テクスチャ命令以外はsamplerが0、テクスチャ命令はsampler < 4（`TEX8`もテクスチャ命令の8個に数える）。
- 8-bitカラー演算の`abs`、`negate`、`saturate`は0。
- `o0`の全成分（xyzw）が書かれる（VS、FSとも）。
- 上限: VS 128命令、FS 64命令（テクスチャ命令は8個まで）、定数各256、サンプラ4、varying 8。

実行時のエラーはない。検証を通ったプログラムは必ず完走する。VSIv1に分岐とループはない。

ホスト側のアセンブラは`tools/vpu/vpuasm.py`（同じ検証をする）。

### 11.4 数値規則

シェーダ命令と固定機能（クリップ、ビューポート、補間、v1の頂点処理）の浮動小数点演算はすべて次に従う。

- IEEE 754 binary32、丸めは最近接偶数。演算の順序は本章の式のとおり（括弧の順）。
- denormalは入力・出力とも同符号の0に倒す（FTZ/DAZ）。
- `MAD`とドット積は融合しない。
- NaNは伝播し、ペイロードは規定しない。カラー出力ではNaNの成分は0とする（§11.9）。

**RCP/RSQ/EX2/LG2**は表引きと線形補間で計算する。表は`tools/vpu/gen_tables.py`が生成する各2049項目の整数表（`tools/vpu/tables/*.hex`、エミュレータは`src/devices/vpu/shader_tables.rs`）で、FPGAも同じ表を使う。`f`を入力の仮数部23 bit、`i = f >> 12`（11 bit）、`t = f & 0xFFF`、`lerp(T) = T[i] + (((T[i+1] - T[i]) * t) >> 12)`（符号付き、算術シフト）とする。`E`は入力の指数（バイアスを除いた値）。

| 表 | 定義 |
|---|---|
| RCP | `T[i] = (floor(2^36 / (2048+i)) + 1) >> 1` |
| RSQ_EVEN | `T[i] = (isqrt(floor(2^61 / (2048+i))) + 1) >> 1` |
| RSQ_ODD | `T[i] = (isqrt(floor(2^60 / (2048+i))) + 1) >> 1` |
| EX2 | `T[i] = round(2^23 × 2^(i/2048))`（最近接偶数） |
| LG2 | `T[i] = round(2^24 × log2(1 + i/2048))`（最近接偶数） |

結果`r`が`[2^23, 2^24]`の固定小数点（`r / 2^24`）で、`r = 2^24`なら仮数0・指数`e`、そうでなければ仮数`r - 2^23`・指数`e - 1`として組み立てる。指数が−126未満なら同符号の0、127超なら同符号の∞。

- `RCP(x)`: `±0`→`±∞`、`±∞`→`±0`、NaN→NaN。それ以外は`r = lerp(RCP)`、`e = -E`、符号は`x`の符号。
- `RSQ(x)`: `|x|`について、0→`+∞`、∞→`+0`、NaN→NaN。`k = E >> 1`（算術シフト）、`E`が偶数ならRSQ_EVEN、奇数ならRSQ_ODD、`e = -k`。
- `EX2(x)`: NaN→NaN、`x >= 128`→`+∞`、`x < -126`→`+0`。`X = floor(x × 2^23)`（仮数部から正確に求める）、`n = X >> 23`、`f = X & 0x7FFFFF`、`r = lerp(EX2)`（`r / 2^23`）。`r = 2^24`なら`2^(n+1)`、そうでなければ仮数`r - 2^23`・指数`n`。
- `LG2(x)`: `|x|`について、0→`-∞`、∞→`+∞`、NaN→NaN。`R = E × 2^24 + lerp(LG2)`を符号付き整数とし、結果は`R / 2^24`をbinary32へ最近接偶数で丸めた値。

誤差は真値に対してRCP/RSQで2 ULP、EX2/LG2で4 ULP以内（LG2は結果の絶対値が0.5以上の範囲）。仕様は上の手順で、誤差は目安である。

**FP16モード**（`SHADER_UPLOAD`の精度=1。VSとFSで使える）: `v`と`c`の読み出し値、テクスチャ結果を含むすべての命令結果を次の規則で丸める。値はbinary32のまま保持する。命令単位の`H`フラグ（§11.3）は同じ規則をその命令のソースと結果にだけ適用する。

1. 仮数を10 bitへ最近接偶数で丸める（指数の範囲は見ない）。
2. 結果の絶対値が`2^-14`未満なら同符号の0、指数が15を超えれば同符号の∞。NaNはそのまま。

固定機能（補間、深度、ブレンド）はモードによらずbinary32である。

### 11.5 コマンド

| Opcode | 名称 | Payload |
|---:|---|---|
| `0x20` | SHADER_UPLOAD | `id, stage, count, count×4 words` |
| `0x21` | SET_SHADER | `vs_id, fs_id` |
| `0x22` | SET_CONST | `stage, first, count, count×4 binary32` |
| `0x23` | SET_ATTR_LAYOUT | `stride, n, n×(slot, format, offset)` |
| `0x24` | SET_SAMPLER | `unit, texture_id, mode` |
| `0x25` | DRAW_V2 | `vertex_base, vertex_count, index_base, index_count, topology` |
| `0x26` | SET_TEXTURE | `id, base, format, width, height, levels` |
| `0x27` | SET_BLEND | `enable, rgb_equation, alpha_equation, constant_rgba` |

不正なpayloadはすべて`COMMAND_ERROR`とし、状態を変えない（描画しない）。アドレスはすべてVRAM先頭からのbyte offsetで、VPUはメインRAMを読まない。頂点・インデックス・テクスチャはCPUかDMAでVRAMへ置く。

- **SHADER_UPLOAD**: `stage`は`[3:0]` 0=VS、1=FS、`[7:4]` 精度（0=FP32、1=FP16。VSとFSの両方で使える）、他は0。payload長は`3 + count×4`。§11.3の検証を通ったプログラムをIDで登録し、同じIDは置き換える。VSとFSは同じID空間を使う。
- **SET_SHADER**: 使うVSとFSのID。`0xFFFFFFFF`は未選択。登録されていないIDやステージ違いはエラー。プログラムはIDで覚え、描画時に引く（同じIDへの再登録は次の描画から効く）。v1の描画コマンドはこの選択を使わない。
- **SET_CONST**: `stage`（0=VS、1=FS）の定数`first`〜`first+count-1`を設定する（`first + count <= 256`）。
- **SET_ATTR_LAYOUT**: `stride`は4〜256で4の倍数、`n`は0〜16。`slot`は0〜15で重複なし。`format`は`[3:0]`型（0=F32、1=U8N、2=S16N、3=U16）、`[7:4]`成分数1〜4、他は0。`offset`は型の大きさの倍数で、`offset + 成分数×大きさ <= stride`。値はビッグエンディアン。U8Nは`v / 255`、S16Nは`max(v / 32767, -1)`（binary32の正しく丸めた除算）、U16は整数値。足りない成分と指定のないslotは`(0, 0, 0, 1)`。
- **SET_SAMPLER**: `unit`は0〜3。`texture_id`は`0xFFFFFFFF`で解除。テクスチャはIDで覚え、描画時に引く。`mode`は§11.6。
- **SET_TEXTURE**: VRAM上のテクスチャをIDで登録する（v1の`TEXTURE_UPLOAD`と同じID空間で、置き換える）。§11.6。
- **SET_BLEND**: §11.9。
- **DRAW_V2**: `topology`は`[1:0]` 0=リスト、1=ストリップ、2=ファン、`[8]` インデックス幅（0=U16、1=U32）、他は0。`index_base = 0xFFFFFFFF`ならインデックスなしで頂点を順に使い、`index_count`は0でなければならない。エラーになる条件: VSかFSが未選択、属性配置が未設定、FSが使うサンプラにテクスチャがない、`vertex_base`が4の倍数でない、`vertex_count`が0か65536超、頂点範囲`vertex_base + vertex_count × stride`かインデックス範囲がVRAMを超える、インデックスが整列していない（U16は2、U32は4の倍数）か`vertex_count`以上の値を含む、`index_count`が2^20超、使う頂点数がリストで3の倍数でない・3未満。これらは描画前にすべて確かめ、エラーなら何も描かない。ストリップの`k`番目の三角形は`k`が偶数なら`(k, k+1, k+2)`、奇数なら`(k+1, k, k+2)`、ファンは`(0, k+1, k+2)`。

### 11.6 テクスチャとサンプラ

**SET_TEXTURE**: `format`は`[3:0]` 0=RGBA4444（2 byte/texel）、1=RGBA8888（4）、2=RGBA16F（8）、3=RGBA32F（16）、`[8]` キューブマップ、他は0。CAPSの対応ビット（bit10/bit11）が立たない実装では形式2/3を不正な形式として扱い、既存の登録を保つ。`width`、`height`は1〜1024、`levels`は1〜`floor(log2(max(width, height))) + 1`。キューブマップは正方形。`base`は4の倍数で、全体がVRAMに収まる。

配置: 面（キューブマップは+X, −X, +Y, −Y, +Z, −Zの6面、それ以外は1面）ごとに、レベル0から順に画像を並べる。レベル`l`の大きさは`max(1, width >> l)` × `max(1, height >> l)`、画像は行優先で上から下、各画像の大きさは4 byteの倍数へ切り上げる。RGBA8888の画素はR, G, B, Aのbyte順（カラーターゲットと同じなので、描画結果をそのままテクスチャにできる）、RGBA4444は16-bitビッグエンディアンで`R:G:B:A`の各4 bit、各ニブルを`n × 17`へ展開する。RGBA16FはR, G, B, Aの各16-bitビッグエンディアンbinary16、RGBA32Fは各32-bitビッグエンディアンbinary32で、アドレスの小さい側からRを置く。テクスチャはサンプル時にVRAMから読むので、登録後の内容の変更は次の描画から見える。

形式2/3はサンプル時にbinary32のRGBAへデコードする。RGBA16Fは指数部が0（0とsubnormal）のhalfを同符号の0として読む（DAZ16）。RGBA32Fはdenormalを同符号の0として読む（DAZ）。±∞とNaNはそのまま写し、範囲はクランプしない。FP16/FP32のテクスチャは負値と1超の値を保持できる。

**SET_SAMPLERのmode**: `[1:0]` U方向、`[3:2]` V方向のラップ（0=REPEAT、1=CLAMP、2=MIRROR）、`[4]` 拡大時バイリニア、`[5]` 縮小時バイリニア、`[7:6]` ミップ（0=なし、1=最近傍、2=線形）、`[15:8]` LODバイアス（符号付き4.4固定小数点）、他は0。キューブマップは常にCLAMP。v1のテクスチャ描画は`mode = 0x05`（CLAMP、最近傍、ミップなし）相当を使う。

**キューブマップの面選択**: `ax, ay, az`を各成分の絶対値とし、`az >= ax`かつ`az >= ay`ならZ面、そうでなく`ay >= ax`ならY面、それ以外はX面（符号ビットで±）。`(sc, tc, ma)`は+X `(−z, −y, ax)`、−X `(z, −y, ax)`、+Y `(x, z, ay)`、−Y `(x, −z, ay)`、+Z `(x, −y, az)`、−Z `(−x, −y, az)`。`s = ((sc × RCP(ma)) + 1) × 0.5`、`t`も同様。2Dテクスチャは`(s, t) = (x, y)`。

**LOD**: FSは2×2の画素（quad、lane 0 = `(x, y)`、1 = `(x+1, y)`、2 = `(x, y+1)`、3 = `(x+1, y+1)`。`x, y`は偶数）単位で実行し、範囲外や未被覆のlaneも補助として計算する。各laneの`(s × W0, t × H0)`（`W0, H0`はレベル0の大きさ）をlane 1 − lane 0、lane 2 − lane 0で差分し、`ρ² = max(dux² + dvx², duy² + dvy²)`、`λ = LG2(ρ²) × 0.5`（quadで共通）にバイアス`bias / 16`を足す（`TXB`はさらに`s0.w`、`TXL`は`λ = s0.w`のみ）。

**フィルタ**: `λ > 0`でなければ（NaNを含む）拡大でレベル0を拡大フィルタで読む。`λ > 0`なら縮小フィルタで、ミップなしはレベル0、最近傍は`min(floor(λ + 0.5), levels−1)`、線形は`l = floor(λ)`、`l >= levels−1`ならそのレベルだけ、そうでなければ`f = floor((λ − floor(λ)) × 256)`でレベル`l`と`l+1`を`(c0 × (256−f) + c1 × f + 128) >> 8`で混ぜる。

レベルの大きさを`w × h`とする。最近傍は`i = floor(s × w)`、`j = floor(t × h)`をラップする。バイリニアは`u = s × w − 0.5`、`i = floor(u)`、`a = floor((u − floor(u)) × 256)`（`v, j, b`も同様）として、ラップした4画素を8-bitのチャンネルごとに`(c00(256−a)(256−b) + c10·a(256−b) + c01(256−a)b + c11·ab + 32768) >> 16`で混ぜる。floorの整数化はNaNを0とし、範囲を飽和する。ラップはREPEATが`i mod w`（非負の剰余）、CLAMPが`[0, w−1]`、MIRRORが`m = i mod 2w`で`m >= w`なら`2w−1−m`。形式0/1の結果はチャンネルごとに`c / 255`（binary32の正しく丸めた除算）。

形式2/3の最近傍はデコードしたテクセルをそのまま返す。バイリニアは形式0/1と同じ`a, b`（0〜255）を使い、`wa0 = (256−a)/256`、`wa1 = a/256`、`wb0 = (256−b)/256`、`wb1 = b/256`として、各チャンネルを`add(add(mul(c00, mul(wa0, wb0)), mul(c10, mul(wa1, wb0))), add(mul(c01, mul(wa0, wb1)), mul(c11, mul(wa1, wb1))))`で混ぜる。ミップ線形も`c = add(mul(c0, (256−f)/256), mul(c1, f/256))`。`add`と`mul`は§11.4のbinary32演算で、形式0/1の整数式は変えない。`TEX8`（§11.13）は形式0/1では8-bit整数をそのまま、形式2/3では`floor(saturate(c) × 255 + 0.5)`（NaNは0）で8-bitへ落とす。

### 11.7 クリッピングとラスタライズ

- クリップはクリップ空間で`x+w`、`w−x`、`y+w`、`w−y`、`z`、`w−z`の6面をこの順に、Sutherland–Hodgmanで行う（距離`>= 0`が内側）。新しい頂点は`t = d_prev × RCP(d_prev − d_cur)`、各値`a_prev + t × (a_cur − a_prev)`。結果は扇形に三角形へ分ける。
- ビューポート: `iw = RCP(w)`、`sx = ((x × iw) + 1) × (W × 0.5)`、`sy = (1 − (y × iw)) × (H × 0.5)`、`z' = z × iw`。`W, H`は描画ターゲットの大きさ。画面座標は`round_half_even(sx × 16)`の1/16画素固定小数点（`X, Y`）。
- 面積`A = (X1−X0)(Y2−Y0) − (Y1−Y0)(X2−X0)`。`A = 0`は描かない。表面はNDCで反時計回り（画面では`A < 0`）で、背面除去が有効なら`A > 0`を捨てる。`A < 0`なら頂点1と2を入れ替えて`A > 0`にする。
- 画素`(x, y)`の中心`P = (16x+8, 16y+8)`でエッジ関数`E_ab(P) = (Xb−Xa)(Py−Ya) − (Yb−Ya)(Px−Xa)`を求め、`e0 = E_12`、`e1 = E_20`、`e2 = E_01`がすべて`> 0`か、`= 0`でその辺がtop-left（`dy < 0`、または`dy = 0`かつ`dx > 0`。`dx, dy`は辺の始点から終点）なら覆う。
- 対象は画素中心が頂点の外接矩形に入り、ターゲット内にある画素。

### 11.8 補間

画素（補助laneを含む）ごとに、`ia = RCP(A)`、`b_k = e_k × ia`（`e_k`は整数からbinary32へ最近接偶数で変換）とする。

- 深度: `z = (z'0 + b1 × (z'1 − z'0)) + b2 × (z'2 − z'0)`（画面空間で線形）。
- 透視補正: `q_k = b_k × iw_k`、`D = (q0 + q1) + q2`、`p1 = q1 × RCP(D)`、`p2 = q2 × RCP(D)`。varyingの各成分は`(a0 + p1 × (a1 − a0)) + p2 × (a2 − a0)`。3頂点で同じ値は正確にその値になる。

### 11.9 深度、ブレンド、カラー出力

- FSが`o1`を書くなら深度は`o1.x`、そうでなければ§11.8の`z`。NaNの画素は捨て、`[0, 1]`へクランプしてからZテスト（§4.4）。KILで捨てた画素はZもカラーも書かない。深度を書かないFSではZテストをFSの前に行ってよい（結果は同じ）。
- カラー: `o0`の各成分を`c8 = floor(saturate(c) × 255 + 0.5)`（NaNは0）で8-bitにする。
- **SET_BLEND**: `enable`は0か1。`equation`は`[3:0]` srcの係数、`[7:4]` dstの係数、`[10:8]` 演算、他は0。`constant_rgba`は上位byteからR, G, B, A。係数は0 ZERO、1 ONE、2 SRC_COLOR、3 1−SRC_COLOR、4 DST_COLOR、5 1−DST_COLOR、6 SRC_ALPHA、7 1−SRC_ALPHA、8 DST_ALPHA、9 1−DST_ALPHA、10 CONSTANT_COLOR、11 1−CONSTANT_COLOR、12 CONSTANT_ALPHA、13 1−CONSTANT_ALPHA、14 SRC_ALPHA_SATURATE（RGBは`min(As, 255−Ad)`、Aは255）。演算は0 ADD、1 SUBTRACT（src−dst）、2 REVERSE_SUBTRACT、3 MIN、4 MAX（MIN/MAXは係数を使わない）。リセット値は無効（ONE, ZERO, ADD）。
- ブレンドは8-bit整数で、`mul8(a, b) = ((a·b + 128) + ((a·b + 128) >> 8)) >> 8`、ADDは`min(255, mul8(s, Fs) + mul8(d, Fd))`、SUBTRACT/REVERSE_SUBTRACTは0で飽和する。dstはカラーターゲットの現在の8-bit値で、モードによらずメモリの値をそのまま使う（RGB555モードで書いた値もそのまま）。
- 結果のRGBを、`SET_STATE` 7が0なら§2.1のRGB555量子化（画素座標のBayer）、1なら量子化せずそのまま8-bitで書く。Aはそのまま、書き込みマスク（`SET_STATE` 6）のチャンネルだけ書く。

### 11.10 v1コマンドとの互換

v1の描画コマンドは組み込みの頂点処理と組み込みFSで定義し直し、§11.7以降は共通である。初版の固定機能ラスタライザ（RTLの`vpu_plane_raster`とビット一致していた実装）は廃止し、描画結果は初版とビット単位では一致しない（画素中心のサンプリングとtop-left rule、UVの透視補正、RCP表による除算）。

- 組み込みの頂点処理: §6.5〜6.6の行列変換、法線行列、ライティングを§11.4の規則で計算する。行列とベクトルの積は行ごとの`DP4`、行列の積は`DP4`、法線行列は上3×3の行の外積を`RCP(det)`倍したもの（`det`は行0と「行1×行2」の`DP3`、`|det| <= 2^-23`は特異）、正規化は`v × RSQ(DP3(v, v))`（`DP3(v, v) <= 2^-46`か非有限なら`(0, 0, 1)`）、shininess 16は4回の2乗、ライトの寄与は`((ambient + diffuse) + specular) + emission`の順に足す。flatは3頂点に頂点0の色を入れる。varyingは`v1 = 色`、`v2 = (u, v, 0, 1)`。
- 組み込みFS: 色のみ`MOV o0, v1`、テクスチャのみ（NONE）`TEX o0, v2, s0`、変調（FLAT/GOURAUD）`TEX r0, v2, s0; MUL o0, r0, v1`。サンプラ0にコマンドのテクスチャを`mode = 0x05`で使い、ゲストの`SET_SAMPLER`は変えない。
- `SET_STATE`のZ設定、カリング、書き込みマスクと`SET_BLEND`はv1とv2の描画に共通に効く。

### 11.11 リセット

SOFT_RESETは、VSとFSを未選択、定数を0、属性配置を未設定、全サンプラを未割り当て（mode 0x05）、ブレンドを無効、カラー出力の精度をRGB555にする。登録済みのシェーダとテクスチャは残る。

### 11.12 packed FP16（v2.1）

`CAPS` bit8。`r`、`c`、`v`の各32-bit語を2つのbinary16として解釈する。上位16-bitが先の要素（`hi`）、下位16-bitが後の要素（`lo`）で、binary16は符号1 bit、指数5 bit、仮数10 bitである。1命令で8個のhalfを処理する。`v`と`c`は元のビット列のまま読み（binary32のDAZは掛けない）、指数部が0のhalfは同符号の0として読む（DAZ16）。`SET_CONST`は32-bit語をそのまま保持するので、ホストがpackedの定数を作れる。dstは`r`のみ（`UPH0`/`UPH1`だけ`o`も可）。

- 演算は厳密な結果を1回だけFP16へ丸める（`ADD`、`MUL`）。`PMAD`は非融合で、`p = round16(a × b)`、`d = round16(p + c)`。
- `abs`/`negate`は2つのhalfの符号bitに別々に効く。`saturate`はhalfごとに`[0, 1]`へクランプし、NaNは0。`PKH`はbinary32の入力に`saturate`を掛け、`UPH0`/`UPH1`はbinary32の結果に掛ける。
- NaNは伝播し、ペイロードは規定しない。swizzleは語単位（x/y/z/w）で、halfの入れ替えはできない。
- `PKH`: `d.x = (h(s0.x), h(s0.y))`、`d.y = (h(s0.z), h(s0.w))`、`d.z = (h(s1.x), h(s1.y))`、`d.w = (h(s1.z), h(s1.w))`。`h`はFP16丸め（§11.4）で、NaNは`0x7E00`。
- `UPH0`: `d = (hi(s0.x), lo(s0.x), hi(s0.y), lo(s0.y))`、`UPH1`: `d = (hi(s0.z), lo(s0.z), hi(s0.w), lo(s0.w))`。halfからbinary32へは厳密に変換する（subnormalを含む）。

Hフラグは0。VSとFSの両方で使える。`SHADER_UPLOAD`のFP16精度はpackedの語には適用しない（レジスタは常に元のビット列）。使わないsrcのワードは0。

### 11.13 8-bit固定小数点のカラー演算（v2.1）

`CAPS` bit9。FSのみ。32-bitの語をRGBA8（Rが上位byte、Aが下位byte）として扱う。vec4のレジスタ1本は4つのRGBA8を持つ。値は0〜255の符号なし整数で、`c / 255`が実数値である。演算はbyteごとに行い、`mul8(a, b) = ((a·b + 128) + ((a·b + 128) >> 8)) >> 8`（§11.9のブレンドと同じ定義）を使う。

- `PK8`: `d = pack(s0.xyzw)`。`c8 = floor(saturate(c) × 255 + 0.5)`（NaNは0）で、結果のRGBA8を全語へ複製する。
- `UP8`: `s0.x`の4 byteを`(R, G, B, A) / 255`（binary32の正しく丸めた除算）へ展開し`d.xyzw`へ入れる。`UP8 → o0`は§11.9の`floor(saturate(c) × 255 + 0.5)`で元の8-bitに戻る。
- `MUL8`、`ADD8`、`SUB8`、`MIN8`、`MAX8`、`LRP8`、`MAD8`、`SPA8`は§11.3の表のとおり。`SPA8`は各語のA byteを4 byteすべてへ複製する。
- `TEX8`は`TEX`と同じ座標・LOD・フィルタ（§11.6）でサンプルし、結果を`c / 255`へ割らずにRGBA8のまま全語へ複製する。形式2/3では§11.6のとおり`floor(saturate(c) × 255 + 0.5)`で8-bitへ落とす。sampler < 4で、テクスチャ命令の上限8個に含める。

`abs`、`negate`、`saturate`、Hフラグはすべて0（整数演算は飽和済み）。`SHADER_UPLOAD`のFP16精度もこれらの語には適用しない。swizzleは語単位で使える。dstは`r`のみ（`UP8`だけ`o`も可）。使わないsrcのワードは0。

### 11.14 VSIv2: 分岐とループ

`CAPS` bit12。`SHADER_UPLOAD`のstage wordはbit3:0がステージ、bit7:4が精度、bit11:8がISAの版（0=VSIv1、1=VSIv2）で、他は0。VSIv1のプログラムの意味は変わらない。VSIv1のプログラムに下の命令があれば不正である。FPGAは未実装で、`CAPS` bit12が立たない。

| Op | 命令 | src数 | 意味 |
|---:|---|---:|---|
| `12` | LDC | 2 | `d = c[clamp(N + floor(s1.x), 0, 255)]`。`N`はsrc0の定数番号 |
| `30` | IFcc | 2 | `s0.x cc s1.x`が真のレーンだけが次を実行する |
| `31` | ELSE | 0 | `IF`に入ったレーンのうち条件が偽のレーンへ切り替える |
| `32` | ENDIF | 0 | `IF`を閉じる |
| `33` | LOOP | 0/1 | 本体を繰り返す。回数は即値`max`、srcがあれば`min(floor(s0.x), max)` |
| `34` | ENDLOOP | 0 | `LOOP`を閉じる |
| `35` | BRK / BRKcc | 0/2 | 条件が真のレーンが一番内側のループを抜ける |
| `36` | CONT / CONTcc | 0/2 | 条件が真のレーンが一番内側のループの次の回へ進む |

**エンコード**（§11.3の4ワード）:

- 制御命令（`30`〜`36`）はdstを持たず、`saturate`、sampler、Hは0。`IF`、`BRK`、`CONT`の条件は`W0[23:21]`（0=無条件、1=LT、2=GE、3=EQ、4=NE、5〜7は不正）。`IF`は0を指定できない。無条件の`BRK`/`CONT`はsrcを持たない。
- `LOOP`は`W0[23:16]`が`max`（1〜255）、`W0[15]`がsrc0の有無。他のbitは0。
- `LDC`は通常の演算と同じdst、write mask、`saturate`、Hを持つ。src0は定数バンクだけで、`swizzle`、`abs`、`negate`は読んだ値に適用する。src1の`x`が添字のオフセット。
- 使わないsrcのワードは0。

**実行**:

- 条件はソースの読み出し規則（§11.3、FP16モードの丸めを含む）の後の値をbinary32で比較する。NaNを含む比較は`NE`だけが真。
- `LOOP`の回数はレーンごとに決め、NaNと負値は0。`LDC`のオフセットのNaNは0。
- レーンごとに実行マスクを持つ。レジスタと出力の書き込み、`KIL`は有効なレーンだけに効く。`KIL`されたレーンは補助laneとして実行を続ける。
- FSは2×2のquadのまま実行する。発散した分岐内のテクスチャ命令の自動LOD（§11.6）は、無効なレーンを含む4レーンのその時点の座標レジスタ値から求める。
- 深度を書くFS（どこかに`o1`への書き込みがある）では、`o1.x`の初期値は§11.8の`z`とする（書かない経路のレーンはその深度になる）。他の出力の初期値は0。

**静的検証**（§11.3の検証に加える）:

- `IF`/`ELSE`/`ENDIF`と`LOOP`/`ENDLOOP`は正しく入れ子になり、`ELSE`は1つの`IF`に1回まで。`BRK`/`CONT`はループ内だけ。`END`はブロックの外。
- 入れ子は合わせて8段、うち`LOOP`は4段まで。
- 静的な命令数はVS 256、FS 128まで（`LIMITS`はVSIv1の上限を返す）。テクスチャ命令の静的な数はVSIv1と同じ8個まで。
- 最悪実行命令数は、各命令を外側の`LOOP`の`max`の積として数え、VS 4096、FS 1024まで。テクスチャ命令の最悪実行数は32まで。`ELSE`の両側はどちらも数える。
- `o0`の全成分の書き込みは、経路を問わずプログラム全体で判定する（書かない経路の成分は0）。

この検証を通ったプログラムは必ず完走する。
