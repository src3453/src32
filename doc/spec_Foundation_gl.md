# libgl: OpenGL 1.1 互換レイヤー（Foundation）

libgl は Foundation のプログラムに OpenGL 1.1 の API を提供する WAL「gl」1.0（`/lib/gl.1.wal`、ソースは [`foundation/lib/gl`](../foundation/lib/gl)）です。固定機能パイプラインを VPU v2 の VSI シェーダ（[VPU 仕様 §11](spec_VPU.md)）に変換し、`/dev/vpu` の v2 コマンドとクライアントヒープ（[API 仕様 §9.9](spec_Foundation_API.md)）で描きます。GLSL ES 1.00 のシェーダ（§5）も使えます。見本と動作確認は `gldemo`（[シェル仕様](spec_Foundation_shell.md)）、テストは `foundation/tests/gl` です。

## 1. 使い方

```c
#include <GL/fndgl.h>   /* <GL/gl.h> も含む */

if (fndglInit(FNDGL_DOUBLE) != FND_OK) return 1;
for (;;) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    /* ... GL 1.1 の呼び出し ... */
    fndglSwapBuffers();
}
fndglTerminate();
```

ビルドでは `--import-wal /lib/gl.1.wal`（`foundation/boot/build.py` の `GL_COMMANDS`）を指定します。1つのプロセスに1つの文脈で、`/dev/vpu` は1プロセスしか開けないので、別のプロセスが描いている間の `fndglInit` は BUSY です。

### 1.1 WAL ABI と float

WAL の呼び出し規約は float／double の引数と戻り値を持てません（`u32`、`i32`、`ptr` だけ）。そこで、整数かポインタだけを取る関数は GL の名前のまま export し、float／double を取る関数（`glVertex3f`、`glRotatef`、`glClearColor`、`glFrustum` など）は `<GL/gl.h>` の `static inline` 関数にして、値の bit 列を `fgl_*` の export（`fgl_Vertex4`、`fgl_Rotate`、`fgl_ClearColor`、`fgl_Frustum` など）へ渡します。double は float に丸めます。`GLboolean` を返す関数（`glIsEnabled` など）も同じく inline で、export は `GLuint` を返します。export の一覧は `foundation/lib/gl/gl.exports` です。

### 1.2 `<GL/fndgl.h>`

| 関数 | 説明 |
|---|---|
| `fndglInit(flags)` | `/dev/vpu` を開き、GL の初期状態を作って画面を不透明の黒で消す。`FNDGL_HIGH` は 640×480、`FNDGL_DOUBLE` はダブルバッファ、`FNDGL_KEEP_CONSOLE` はコンソールの画面モードを変えない、`FNDGL_DITHER` は RGB555 とディザで描く（既定は RGB888）。エラーは `/dev/vpu` の状態、VPU に v2（シェーダ、ブレンド、VRAM テクスチャ）かヒープ 256 KiB がなければ UNSUPPORTED、メモリ不足は NO_MEMORY |
| `fndglSwapBuffers()` | 溜まった描画を送り、ダブルバッファなら次の VSync を待って（`/dev/fb0` を読み取りで開けたとき）flip する。シングルバッファなら VPU が idle になるまで待つ |
| `fndglTerminate()` | 描画の完了を待って `/dev/vpu` を閉じ（VPU の面は消える）、コンソールの画面モードを戻す |
| `fndglGetSize(&w, &h)` | 描画面の大きさ |
| `fndglDeviceErrors()` | idle を待ってから VPU の STATUS の sticky なエラー（`0x08` COMMAND_ERROR、`0x10` TARGET_ERROR、`0x20` FIFO_OVERFLOW）を返し、消す。0 でなければ libgl の不具合かハードウェアの上限超え |

- コンソールは `FNDGL_KEEP_CONSOLE` がなければ解像度に合う画面モード（40 桁、`FNDGL_HIGH` なら 8×16）へ切り替え、`fndglTerminate` で戻します（`objview` と同じ）。
- 640×480 のダブルバッファは VRAM が 9 MiB 以上必要です。足りないときは黙ってシングルバッファにし、`GL_DOUBLEBUFFER` は 0 を返します。
- VPU の透明な画素はその下のコンソールを見せるので、libgl は面の alpha を常に 255 に保ちます（`glClear` は alpha 255 で消し、alpha の書き込みは常にマスク）。フレームバッファに alpha はなく、`GL_DST_ALPHA` は 1 として働きます。

## 2. 実装の構成

| ファイル | 内容 |
|---|---|
| `gl.c` | 状態、行列、照明・フォグの定数、問い合わせ、表示リスト。API と表示リストの再生は1つの `fgl_dispatch` を通る |
| `draw.c` | プリミティブの組み立て、頂点バッチ、VPU の状態同期、コマンド送信、頂点配列、`glClear` |
| `tex.c` | テクスチャ（ヒープの割り当て、画素の変換、ミップマップ生成、パラメータ） |
| `vsi.c` | 固定機能の VSI プログラムの生成（頂点プログラム、フラグメントプログラム） |
| `fndgl.c` | 文脈の初期化と終了、スワップ |

### 2.1 描画の流れ

1. `glBegin`／`glEnd` の間の頂点（頂点配列も同じ経路）は、現在の色・法線・テクスチャ座標とともに40 byte の頂点（位置 F32×4、法線 F32×3、色 U8N×4、テクスチャ座標 F32×2）になります。
2. プリミティブの組み立てで三角形（ポリゴン、四角形、帯、扇はすべて三角形へ分ける）、線、点にします。フラットシェーディングは GL の規則の頂点（三角形・四角形は最後、`GL_POLYGON` は最初）の色と法線を全頂点に写します。
3. 三角形はそのままバッチに積みます。線と点は CPU でクリップ座標へ変換し、画面上で `glLineWidth`／`glPointSize` 画素の四角形（2つの三角形）にしてバッチに積みます（線は手前のクリップ面で切ります）。
4. 状態が変わる直前（`fgl_change`）、バッチが満ちたとき、`glFlush`／`glFinish`／`fndglSwapBuffers` でバッチを描きます。描く前に、変わった定数（`SET_CONST`）、プログラム（`SHADER_UPLOAD`／`SET_SHADER`）、`SET_STATE`、`SET_BLEND`、テクスチャ（`SET_TEXTURE`／`SET_SAMPLER`）、描画矩形（`VPU_SET_RECT`）を送り、頂点をヒープのリング（`VPU_HEAP_WRITE`）へ書いて `DRAW_V2` を送ります。送った状態は覚えておき、同じものは送り直しません。
5. コマンドは文脈のバッファ（約 1100 語）に溜め、満ちるか描画の区切りで `fnd_vpu_submit` します。FIFO が満ちていれば idle を待って続けます。

### 2.2 ヒープの使い方

クライアントヒープ（8 MiB の VRAM では 512 KiB、`0xB00000` 以上なら `0xA00000` から上）の先頭の 1/4（最大 1 MiB）を頂点のリング、残りをテクスチャに使います。リングが一周するときは VPU の idle を待ってから先頭へ戻ります。テクスチャは first fit で置き、名前を消すと領域は空きます。ヒープへの書き込みは FIFO と順序がないので、テクスチャを書く前は必ずバッチを描いて idle を待ちます。

### 2.3 ビューポート、奥行きの範囲、シザー

VPU は NDC をターゲット全体へ写し、深度の範囲は `[0, 1]` です。libgl は描画矩形（ビューポートと画面の共通部分。`GL_SCISSOR_TEST` のときはさらにシザーの箱との共通部分）を `VPU_SET_RECT` でターゲットにし、ビューポートをその中への拡大と移動、`glDepthRange` を z の拡大と移動として MVP 行列の前に掛けます。こうしてクリップは GL と同じくビューポートの縁で起き、シザーは描画矩形の縁で起きます。`glClear` はビューポートに関係なく、シザーが有効ならその箱、そうでなければ画面全体を消します。

### 2.4 頂点プログラム（vsi.c）

キーは照明の有無、線・点（変換済み）、テクスチャ、テクスチャ行列が単位か、フォグの式、`GL_NORMALIZE`、ローカルビューア、`GL_COLOR_MATERIAL` が追う項、shininess が 0 か、と光源ごとの種類（平行・点）、減衰・スポット・スポット指数の有無です。光源と材質の積は CPU で定数にし、`GL_COLOR_MATERIAL` が追う項だけをプログラムで頂点の色と掛けます。平行光源の環境光は頂点によらないので定数にまとめます。スペキュラはハーフベクトル（無限遠の視点なら光源ごとの定数）と `LG2`／`MUL`／`EX2` の累乗で、N·L が正のときだけ足します。フォグの係数は目の空間の `|z|` から求めます（線形、`EXP`、`EXP2`）。

VSIv1 の頂点プログラムは 128 命令までです。光源を多く使ってこれを超えると、VPU が VSIv2 を持つ（`CAPS` bit12）なら VSIv2（256 命令まで）として送り、それも超えるか VSIv2 がなければ描画を捨てて `GL_OUT_OF_MEMORY` にします。

### 2.5 フラグメントプログラム

キーはテクスチャの有無と環境モード（`MODULATE`、`REPLACE`、`DECAL`、`BLEND`、`ADD`）、テクスチャの内部形式が色と alpha を持つか、アルファテストの関数、フォグの有無です。アルファテストは比較の結果から `KIL` を作ります。プログラムは頂点・フラグメントとも16個ずつキャッシュし、ID は頂点 `0x474C0000`＋slot、フラグメント `0x474C0100`＋slot、テクスチャは `0x474C2000`＋名前です。

## 3. 対応範囲

OpenGL 1.1 の次の機能に対応します。

- `glBegin`／`glEnd` の10種のプリミティブ、`glVertex`／`glColor`／`glNormal`／`glTexCoord`（2〜4 成分、q で割る）、`glRect`。
- 行列（`glMatrixMode`、`glLoadIdentity`、`glLoadMatrix`、`glMultMatrix`、`glPushMatrix`／`glPopMatrix`、`glRotate`、`glTranslate`、`glScale`、`glFrustum`、`glOrtho`）。スタックの深さは modelview 32、projection 4、texture 4。
- `glViewport`、`glDepthRange`、`glScissor`。
- 照明（光源 8 個、平行・点・スポット、減衰、`GL_LIGHT_MODEL_AMBIENT`、`GL_LIGHT_MODEL_LOCAL_VIEWER`、`glMaterial`、`glColorMaterial`、`GL_NORMALIZE`）。
- `glShadeModel`、`glCullFace`、`glFrontFace`、`glPolygonMode`、`glDepthFunc`、`glDepthMask`、`glColorMask`（RGB）、`glBlendFunc`、`glAlphaFunc`、`glFog`、`glLineWidth`、`glPointSize`、`glClear`、`glClearColor`、`glClearDepth`。
- テクスチャ（`glGenTextures`、`glBindTexture`、`glDeleteTextures`、`glTexImage2D`、`glTexSubImage2D`、`glTexParameter`、`glTexEnv`、`glPixelStorei` の unpack、`GL_GENERATE_MIPMAP`）。内部形式は 1〜4 と `GL_ALPHA`、`GL_LUMINANCE`、`GL_LUMINANCE_ALPHA`、`GL_INTENSITY`、`GL_RGB`、`GL_RGBA` と大きさ付きの名前。画素の形式は `GL_RGB`、`GL_RGBA`、`GL_BGR`、`GL_BGRA`、`GL_LUMINANCE`、`GL_LUMINANCE_ALPHA`、`GL_ALPHA`、`GL_RED`／`GREEN`／`BLUE` で、型は `GL_UNSIGNED_BYTE` だけです。VPU には RGBA8888 で置きます。ラップは `GL_REPEAT`、`GL_CLAMP`、`GL_CLAMP_TO_EDGE`、`GL_MIRRORED_REPEAT`、フィルタは6種すべて。
- 頂点配列（`glVertexPointer` ほか4種、`glArrayElement`、`glDrawArrays`、`glDrawElements`）。
- 表示リスト（`glGenLists`、`glNewList`（`GL_COMPILE`、`GL_COMPILE_AND_EXECUTE`）、`glEndList`、`glCallList`、`glCallLists`、`glListBase`、`glDeleteLists`、`glIsList`）。名前は 4095 まで、入れ子は 64 段まで。
- 問い合わせ（`glGetError`、`glGetString`、`glGetIntegerv`、`glGetFloatv`、`glGetBooleanv`、`glGetDoublev`、`glIsEnabled`、`glGetLight`、`glGetMaterial`、`glGetTexParameter`、`glGetTexLevelParameter`、`glGetTexEnv`）。

`glGetString(GL_EXTENSIONS)` は `GL_EXT_bgra`、`GL_EXT_texture_edge_clamp`、`GL_SGIS_texture_edge_clamp`、`GL_ARB_texture_mirrored_repeat`、`GL_SGIS_generate_mipmap`、`GL_EXT_rescale_normal` です。

## 4. GL 1.1 との違い

- **ない機能**: ステンシル、アキュムレーションバッファ、`glReadPixels`／`glDrawPixels`／`glBitmap`／`glCopyTex*`、選択とフィードバック、評価子、クリップ面、`glTexGen`、1D テクスチャ、テクスチャの境界、カラーインデックスモード、ポリゴンオフセット、線と点のスムーズ・点線。有効にする名前（`GL_STENCIL_TEST`、`GL_TEXTURE_1D`、`GL_CLIP_PLANE0` など）は受け付けて何もしません。
- **表示リスト**に入るのは状態・行列・頂点・描画・`glClear`・`glBindTexture`・`glTexParameter`・`glTexEnv`・`glCallList` などで、`glTexImage2D`／`glTexSubImage2D`、`glGenTextures`、`glPixelStorei`、頂点配列の設定は記録せず、その場で実行します（`glDrawArrays` などは配列から読んだ頂点として記録します）。`fndglInit` の前の GL の呼び出しは何もしません。
- **線と点**には照明が掛かりません（現在の色で描きます）。太さ・大きさは画素単位の四角形です。
- **両面照明**（`GL_LIGHT_MODEL_TWO_SIDE`）は受け付けるだけで、裏面の材質（`GL_BACK`）は無視します。
- **`GL_RESCALE_NORMAL`** は `GL_NORMALIZE` と同じに働きます。
- **深度関数 `GL_NOTEQUAL`** は VPU にないので `GL_ALWAYS` として働きます。
- **`glColorMask` と `glClear`**: VPU の `CLEAR` は書き込みマスクを見ないので、色の一部を隠した `glClear` も全成分を消します。
- **深度の消去値**: エミュレータの VPU は `CLEAR` の深度を常に 1.0 で消します（`glClearDepth` の値は送りますが反映されません）。
- **テクスチャ**: 大きさは 1〜1024 で、2のべき乗でなくても受け付けます。ミップマップのレベルはレベル 0 と大きさが合うものだけを使い、レベルの揃わないテクスチャ（既定の縮小フィルタ `GL_NEAREST_MIPMAP_LINEAR` でレベル 0 だけのものを含む）は GL のとおりテクスチャなしになります。`GL_GENERATE_MIPMAP` は `glTexImage2D` のレベル 0 で作り、`glTexSubImage2D` では作り直しません。`GL_INTENSITY` の `GL_BLEND` の alpha は `Af × It` です。ヒープに全ミップマップが入らないときはレベル 0 だけを置きます。テクスチャの名前は 511 まで。
- **数値**: VPU の FP32 の規則（[VPU 仕様 §11.4](spec_VPU.md)）で計算します。色は 8 bit で、`FNDGL_DITHER` は RGB555 にディザを掛けます。
- **エラー**: プログラムが VPU の命令数を超えたとき、ヒープが足りないとき、ドライバが拒んだときは `GL_OUT_OF_MEMORY` です。

## 5. GLSL ES 1.00 とシェーダ API

OpenGL ES 2.0 系のプログラマブルシェーダを、同じ文脈で使えます。`#version 100` の GLSL を libgl 内のコンパイラ（`foundation/lib/gl/glsl*.c`）が VSI に翻訳します。コンパイラは libc も OS も使わないので、ホストの C コンパイラでもテストします（`foundation/tests/gl/test_glsl.py`）。

`glUseProgram(0)` なら固定機能、0 以外ならそのプログラムで描きます。深度テスト、ブレンド、カリング、ビューポート、シザー、書き込みマスクは両方に共通です。

### 5.1 API

`glCreateShader`、`glShaderSource`、`glCompileShader`、`glGetShaderiv`、`glGetShaderInfoLog`、`glDeleteShader`、`glCreateProgram`、`glAttachShader`、`glDetachShader`、`glBindAttribLocation`、`glLinkProgram`、`glGetProgramiv`、`glGetProgramInfoLog`、`glUseProgram`、`glDeleteProgram`、`glIsShader`、`glIsProgram`、`glGetAttribLocation`、`glGetUniformLocation`、`glUniform{1,2,3,4}{f,i}[v]`、`glUniformMatrix{2,3,4}fv`、`glVertexAttrib{1,2,3,4}f[v]`、`glVertexAttribPointer`、`glEnableVertexAttribArray`、`glDisableVertexAttribArray`、`glActiveTexture`（`GL_TEXTURE0`〜`GL_TEXTURE3`。固定機能はユニット 0 だけを使います）。

- プログラムの使用中の描画は `glDrawArrays` と `glDrawElements` の三角形（`GL_TRIANGLES`、`GL_TRIANGLE_STRIP`、`GL_TRIANGLE_FAN`、`GL_QUADS`、`GL_QUAD_STRIP`、`GL_POLYGON`）だけです。点と線、`glBegin`、`glArrayElement` は `GL_INVALID_OPERATION` です。
- GLSL を使うプログラムは、リンク中のコンパイラの再帰のために 32 KiB 以上のユーザースタックが必要です（`foundation/boot/build.py` の `GL_COMMANDS`）。コンパイルとリンクの間だけ、ヒープから約 1 MiB（大きなシェーダでは最大 2.25 MiB）を使います。nommu では `heap_hint`（`gldemo` は 1 MiB）で予約してください。
- 頂点属性は 16 個。配列の型は `GL_BYTE`〜`GL_UNSIGNED_INT` と `GL_FLOAT`（`normalized` は ES 2.0 の式）。バッファオブジェクトはなく、ポインタはユーザーのメモリです。
- `glPolygonMode`、`glShadeModel` はプログラムの描画に効きません。表示リストはシェーダ API の呼び出しを記録しません。

### 5.2 言語の対応範囲

- 型: `void`、`float`、`int`、`bool`、`vec2`〜`vec4`、`ivec*`、`bvec*`、`mat2`〜`mat4`、`sampler2D`、これらの 1 次元配列。`int` も binary32 で計算します（整数の除算は 0 方向へ丸めます）。
- 修飾子: `attribute`、`uniform`、`varying`、`const`、`in`／`out`／`inout` の引数。精度修飾子と `precision` 文は読み飛ばします。
- 演算子: 代入と複合代入、`++`／`--`、四則、比較、論理、`?:`、`,`、swizzle、添字。行列とベクトルの積。
- 文: 宣言、`if`／`else`、`for`、`break`、`continue`、`return`、`discard`、ユーザー関数（再帰は不可）。
- 組み込み関数: `radians`、`degrees`、`sin`、`cos`、`tan`、`asin`、`acos`、`atan`、`pow`、`exp`、`log`、`exp2`、`log2`、`sqrt`、`inversesqrt`、`abs`、`sign`、`floor`、`ceil`、`fract`、`mod`、`min`、`max`、`clamp`、`mix`、`step`、`smoothstep`、`length`、`distance`、`dot`、`cross`、`normalize`、`faceforward`、`reflect`、`refract`、`matrixCompMult`、`lessThan`、`lessThanEqual`、`greaterThan`、`greaterThanEqual`、`equal`、`notEqual`、`any`、`all`、`not`、`texture2D`、`texture2DProj`。
- 組み込み変数: `gl_Position`、`gl_PointSize`（書くだけ）、`gl_FragColor`、`gl_FragData[0]`、`gl_FragCoord`。
- プリプロセッサ: `#version 100`、オブジェクト形式の `#define`／`#undef`、`#if`（整数、`defined`、`!`、`&&`、`||`）、`#ifdef`、`#ifndef`、`#elif`、`#else`、`#endif`、`#extension`／`#pragma`／`#line`（無視）。`GL_ES` と `__VERSION__` を定義します。

ない機能（コンパイルエラー）: 構造体、`while`／`do`、関数形式のマクロ、`textureCube`、`texture2DLod`／バイアス付き `texture2D`、`gl_FrontFacing`、`gl_PointCoord`、頂点シェーダのテクスチャ参照。

### 5.3 コード生成

- 生成するコードは分岐のない直線です。`if` の中の代入は条件による選択（`CMP`）に、`discard` は `KIL` にします。ループはコンパイル時に展開するので、`for` の初期値、条件（`添字 比較 定数式`）、増分は定数式に限ります（GLSL ES 1.00 付録 A の形）。展開は 256 回までです。
- ユーザー関数は呼び出し位置に展開します。
- `uniform` の配列を定数でない添字で読むと `LDC` を使うので、VPU に VSIv2（`CAPS` bit12）が必要です。ローカル配列の動的な添字は使えません。
- 命令数は VSIv1 の上限（頂点 128、フラグメント 64）を超えると、VSIv2 がある VPU では VSIv2（256、128）として送ります。どちらも超えるとリンクエラーです。一時レジスタ 16 本を超える場合もリンクエラーです（退避はしません）。
- `sin`／`cos` などは多項式、`pow` は `EX2`／`LG2`、`sqrt` は `RSQ` と `RCP` で計算します。精度は VPU の表（[VPU 仕様 §11.4](spec_VPU.md)）と多項式の誤差（おおむね 1e-4）の範囲です。
- `gl_Position` の後に、ビューポートと深度範囲の拡大・移動（§2.3）を足します。`gl_FragCoord` は描画矩形の位置を加えて GL の窓座標（y 上向き）に直します。
- `uniform` は 1 スカラー／ベクトルが定数 1 本、行列は列の数だけ使います。定数は各ステージ 256 本（リテラルを含む）です。`varying` は 1 変数が 1 本（行列は列数）で 8 本まで、サンプラは 4 個までです。

## 6. 今後

1. 固定機能を GLSL の組み込みシェーダへ移す。VSIv2 の `IF`／`LOOP` を使う直線でないコード生成、構造体、`while`。
2. 頂点バッファオブジェクトをクライアントヒープへ常駐させ、`DRAW_V2` のインデックス描画を使う。
3. GL 1.2〜1.3 の追加（マルチテクスチャ、`GL_ADD` 以外の環境の組み合わせ、`glDrawRangeElements` など）。
