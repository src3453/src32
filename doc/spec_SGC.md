# SGC (Screen Graphics Controller) 仕様

## 1. 位置付け

SGCはスプライト属性を読み、VRAM上の画像を2Dラスタライズするとともに、CPUがMMIO経由で投入するコマンドFIFOから2D図形を描画するグラフィックス供給元である。出力先はVDPの `GP0`～`GP7` のうち1つを選ぶ。SGC内部の描画順は選択GP内に限られ、GP間の前後関係はVDPのGP番号（小さい番号が奥）で決まる。

SGCのFIFOコマンドは線分、塗りつぶし矩形、塗りつぶし三角形、Unifont glyph描画などの基本2Dプリミティブを扱う。CPUはコマンドをMMIOのFIFO DATAレジスタへ書き込み、SGCが順番に処理する。FIFOはコマンドの一部を分断して保持できるが、不完全なコマンドは必要ワードが揃うまで実行しない。

## 2. 初版機能

- VRAM内Sprite Attribute Table (SAT)からスプライト属性を取得し、4bpp indexed patternを64色CLUTでRGBへ変換する。
- X/Y位置、幅/高さ、H/V flip、整数拡大率、透明インデックス、enableを扱う。
- MMIO FIFOから線分、塗りつぶし矩形、塗りつぶし三角形、Unifont glyphを描画する。
- プリミティブの座標を画面領域でクリップし、指定GPへ画素を供給する。
- スプライト内priority/index順と、プリミティブFIFO順を維持する。

初版では任意角度回転、半透明個別指定、衝突判定、スキャンラインsprite上限、BitBltを実装しない。BitBltはDMACの機能として定める（[`spec_BMC_DMAC.md` §2.4](spec_BMC_DMAC.md)）。

## 3. 制約と画素形式

| 項目 | 初版仕様 |
|---|---|
| 表示領域 | 320×240（`RESOLUTION`=0、reset値）、640×480（`RESOLUTION`=1） |
| 最大登録数 | 256 sprites |
| SAT entry | 16 bytes、big-endian |
| sprite位置 | signed 16-bit X/Y、画面左上原点、右/下が正 |
| spriteサイズ | 8-bit幅/高さ、1～64 texels |
| sprite pattern | 4bpp packed indexed pixels、左側pixelを上位nibble |
| sprite palette | 6-bit CLUT index。palette base + texel indexをmodulo 64で参照 |
| sprite透明 | texel index 0を透明 |
| sprite拡大 | X/Y各1～4倍のnearest-neighbor整数拡大 |
| 出力 | SGC全体で選択したGP 1つ |
| FIFO描画色 | 6-bit CLUT index（COLORの下位6 bit） |
| FIFO描画順 | FIFOに投入された順。後から描いた不透明pixelが手前 |

4bppのpattern byte数は `ceil(width * height / 2)`。行ごとにbyte境界へ丸めず、全pixelを連続してpackする。パターン開始アドレスはVRAM相対byte offsetであり、範囲がVRAM外へ出るspriteはそのsprite全体を無効にしてSGCエラーを記録する。

FIFOプリミティブは不透明な単色描画とし、色はSGCの現在のCLUTを参照する。色index 0もFIFO描画では不透明色として扱う。画面外画素は捨てる。LINEの端点は両端を含み、RECTは左上を含み右端・下端を含まない。三角形は頂点を結ぶ辺を含めて塗りつぶす。SCREEN_FILLは描画plane全体を現在色で塗りつぶす。同一共有辺の二重描画は許容する。

## 4. Sprite Attribute Table

各entryは16 bytes。SAT baseは16-byte alignedとする。

| Offset | Size | 内容 |
|---:|---:|---|
| `0x00` | 2 | X: signed 16-bit |
| `0x02` | 2 | Y: signed 16-bit |
| `0x04` | 1 | width texels (1～64) |
| `0x05` | 1 | height texels (1～64) |
| `0x06` | 4 | pattern VRAM byte offset |
| `0x0A` | 1 | palette base (下位6bit) |
| `0x0B` | 1 | priority (0～255) |
| `0x0C` | 1 | scale X (1～4、0は無効entry) |
| `0x0D` | 1 | scale Y (1～4、0は無効entry) |
| `0x0E` | 1 | flags: bit0 enable, bit1 H flip, bit2 V flip |
| `0x0F` | 1 | reserved、書込み0、読出し0 |

不正なサイズ、scale、未定義flag bitを持つentryはそのspriteだけを描画せず、INVALID_SPRITEをstickyに立てる。disabled entryは検査対象外。SAT base+count×16がVRAM範囲外ならSGC設定エラーとしてスプライト描画を行わない。

## 5. 表示順

スプライト同士はpriority昇順、次にsprite index昇順で処理し、後に処理した不透明pixelが手前となる。FIFO描画コマンドはスプライト描画より後に処理され、FIFO順に重ねる。実装はフレーム内の描画タイミングを調整してよいが、SGCの不透明な描画結果についてこの論理順を維持する。透明sprite pixelは書き込みを行わない。`GLYPH`はglyph内の0-bitを透明として書き込まない。

## 6. MMIO

SGC MMIO baseは `0x80010000`、sizeは64 KiB。レジスタは32-bit big-endian、4-byte aligned。byte accessはレジスタ内の対応byte laneに反映する。FIFO DATAへのbyte/halfword書込みは各laneをword latchへ蓄積し、4 laneが揃った時点で1 wordを上位byteからFIFOへ投入する。未定義領域は0を読み、書込みを無視する。

| Offset | Register | Access | 定義 |
|---:|---|:---:|---|
| `0x0000` | ID | R | `0x53474331` ("SGC1") |
| `0x0004` | CONTROL | RW | bit0 enable、bit1 soft reset pulse |
| `0x0008` | STATUS | R/W1C | bit0 BUSY、bit1 INVALID_CONFIG、bit2 INVALID_SPRITE、bit3 FIFO_FULL、bit4 FIFO_ERROR |
| `0x0010` | SAT_BASE | RW | VRAM相対byte offset、16-byte aligned |
| `0x0014` | SPRITE_COUNT | RW | 0～256 |
| `0x0018` | OUTPUT_GP | RW | 0～7 |
| `0x001C` | RESOLUTION | RW | bit0=0: 320×240（reset値）、1: 640×480。他の値は現在値を維持しINVALID_CONFIGを記録 |
| `0x0020` | FIFO_DATA | W | FIFOへ32-bit wordを投入。空きがない場合は投入せずFIFO_FULLを記録 |
| `0x0024` | FIFO_STATUS | R | bit31:16 FIFO内word数、bit15:0 空きword数 |
| `0x0028` | FIFO_CONTROL | RW | bit0 FIFO clear pulse |
| `0x002C` | SURFACE_BASE | RW | コマンドを描く面のVRAM相対byte offset（4の倍数、reset値`0x658000`） |
| `0x0030` | DISPLAY_BASE | RW | 表示する面のVRAM相対byte offset（4の倍数、reset値`0x658000`） |
| `0x0034` | SURFACE_FORMAT | RW | 描画面と表示面の画素形式。0=RGBA8888（reset値）、1=INDEX8。他の値は現在値を維持しINVALID_CONFIGを記録。変更すると現在の`SURFACE_BASE`と`DISPLAY_BASE`の面を（新しい形式の大きさで）0に戻す |
| `0x0038` | SURFACE_WIDTH | RW | 描画面の幅（画素）。0=`RESOLUTION`の幅（reset値） |
| `0x003C` | SURFACE_HEIGHT | RW | 描画面の高さ（画素）。0=`RESOLUTION`の高さ（reset値） |
| `0x0040` | SURFACE_STRIDE | RW | 描画面の行間隔（画素）。0=幅（reset値）。幅より小さい値はINVALID_CONFIG扱い |
| `0x0044` | CLIP_MIN | RW | クリップ矩形の左上。bit15:0=X、bit31:16=Y（reset値0） |
| `0x0048` | CLIP_MAX | RW | クリップ矩形の右下（排他）。bit15:0=X、bit31:16=Y（reset値`0xFFFFFFFF`） |

FIFOは最大256 wordを保持する。FIFO_DATAへの書込みは、空きがない場合にバスを待たせず、そのwordを破棄してFIFO_FULLをstickyに記録する。SGCはenable中、FIFO内の完全なコマンドを投入順に消費する。ラスタライザはバスより速いものとして、コマンドの最後のwordが届いた時点（またはenableした時点）で、FIFOに残る完全なコマンドをすべて実行する（VDP `tick`も同じ処理を行う）。したがってFIFOに残るのは途中までのコマンドだけで、FIFO_FULLはenable=0で保持している間だけ起こる。CONTROLのenable=0では内容を保持する。STATUSのBUSYはenable中にFIFOにwordが残っている場合に立つ。soft resetまたはFIFO clearはFIFOと未完コマンドを破棄する。FIFO clear時にFIFO wordまたは書込み途中のbyte laneが残っていればFIFO_ERRORを記録する。FIFO clearは既に描画したコマンド画素を消去しない。soft resetはFIFO、未完word latchを消去し、`SURFACE_BASE`と`DISPLAY_BASE`をreset値に戻してその面（320×240）を透明にする。それ以外のVRAMは変更しない。

コマンド画素はVRAM上の描画面に保持され、後続コマンドが不透明画素を上書きする。描画面は`SURFACE_BASE`から始まる`RESOLUTION`の解像度のRGBA8888で、画素はメモリ上でR, G, B, Aの順、strideは`width * 4`、大きさは320×240で300 KiB、640×480で1200 KiBである。A=0は透明で、CPUとDMACは描画面を通常のVRAMとして読み書きできる。FIFOコマンドは`SURFACE_BASE`の面に描き、VDPへは`DISPLAY_BASE`の面（同じ形式と大きさ）を出す。どちらを変えても面の内容は変えず、直ちに反映する。整列していないかVRAMに収まらない`SURFACE_BASE`ではINVALID_CONFIGを記録し、コマンドは消費するが画素を捨てる。`DISPLAY_BASE`が同様に不正な場合はINVALID_CONFIGを記録し、描画面を出力しない（spriteは出力する）。リセット時の面（`0x658000`〜、640×480で末尾`0x784000`）はVPUの既定ターゲット（[VPU仕様 §5.1](spec_VPU.md)）と重ならない。各frameでspriteを再ラスタライズしてからこのplaneを重ねる。`RESOLUTION`を変更すると座標系をまたいで画素を保持できないため、現在の`SURFACE_BASE`と`DISPLAY_BASE`の面は透明に戻る（FIFOは保持する）。SGC disabled中はFIFOを消費せず、描画planeも出力しない。

RESET後はSGC disabled、sprite count=0、SAT base=0、output GP=1、`RESOLUTION`=0、`SURFACE_BASE`=`DISPLAY_BASE`=`0x658000`、`SURFACE_FORMAT`=0、FIFO空、status clear、描画plane透明。reserved control bitは0を書き、1を書いた場合はINVALID_CONFIGを記録する。設定値は即時反映し、frame latch/double bufferingは初版に含めない。

### 描画面の大きさとクリップ

`SURFACE_WIDTH`／`SURFACE_HEIGHT`／`SURFACE_STRIDE`は**描画面（`SURFACE_BASE`）だけ**の形を決める。座標は面の左上が原点で、面の外とクリップ矩形（`CLIP_MIN`〜`CLIP_MAX`を面と交差させたもの）の外には描かない。面の大きさは`stride × height`画素（1画素の大きさは形式による）がVRAMに収まる必要がある。`RESOLUTION`の変更や形式の変更は`DISPLAY_BASE`の面（`RESOLUTION`の大きさ）と描画面を0に戻す。表示面（`DISPLAY_BASE`）は常に`RESOLUTION`の大きさで、`stride=width`である。`SCREEN_FILL`はクリップ矩形の内側だけを塗る（既定では面全体）。`CLIP_MAX`が`CLIP_MIN`以下なら何も描かない。ウィンドウごとのバッファへ描くには、`SURFACE_BASE`にそのバッファ、`SURFACE_WIDTH/HEIGHT`に窓の大きさ、`CLIP`に再描画する矩形を書いてからコマンドを投入し、BUSYが解けてから次の窓へ切り替える。

### INDEX8 面

`SURFACE_FORMAT`=1のとき、描画面と表示面は1画素1 byteのCLUT indexで、strideは`width`、大きさは320×240で75 KiB、640×480で300 KiBである（RGBA8888の1/4。既定の8 MiBでも640×480の面を複数置ける）。index 0は透明で、`SET_COLOR`は`bit7:0`のindex（0〜255、`bit23:8`は0）を取り、色を0にしたコマンドは面の画素を0（透明）に書く。`SCREEN_FILL`も同様で、色0なら面全体が透明になる。それ以外の画素規則（clip、LINE、RECT、TRIANGLE、ELLIPSE、GLYPH）はRGBA8888と同じで、書き込む値がindexになるだけである。表示するときは各index（0以外）をVDPのCLUT（256色）で引いて不透明にし、spriteの上に重ねる。CLUTはGP・SGC共有で、spriteが使うのは先頭64色のままである。RGBA8888のときの`SET_COLOR`は従来どおり`bit5:0`（0〜63）である。`SURFACE_BASE`とINDEX8の面は4の倍数で整列し、VRAMに収まる必要がある。CPUとDMACは面を通常のVRAMとして読み書きでき、INDEX8の面はVDPのINDEX8ビットマップ（640×480は[VDP仕様](spec_VDP.md)のモード3）と同じ並びなので、DMACのBitBltでビットマップへ複写できる。

### ダブルバッファ

reset時は`SURFACE_BASE`と`DISPLAY_BASE`が同じで、ダブルバッファではない。使う場合は`SURFACE_BASE`を裏の面にしてコマンドを投入する。FIFOはVDP `tick`で実行され、実行時点の`SURFACE_BASE`に描くので、STATUSのBUSYが解けるまで`SURFACE_BASE`を変えない。完了後に`DISPLAY_BASE`へ裏の面を書き、`SURFACE_BASE`を元の表の面にする。描画面は前のframeの内容が残るので、必要なら`SCREEN_FILL`で塗り直す。`SCREEN_FILL`は不透明色なので、透明に戻す場合はCPUかDMACで面を0にする。spriteは面に描かれず、ダブルバッファの対象外である。VBlankでのラッチはしない。

## 7. FIFOコマンド形式

各コマンドは32-bit word列で表し、すべてbig-endianでFIFOへ投入する。wordのbit31:24がopcode、bit23:0がopcode固有データである。SET_COLORのbit5:0を除くbit23:6と、他の既知opcode wordのbit23:0は0とする。整数座標は符号付き16-bitで、現在の`RESOLUTION`が定める320×240または640×480の座標系を使う。座標値は画面外を指定でき、描画時にclipする。

| Opcode | コマンド | Word列 (opcode wordを含む) |
|---:|---|---|
| `0x01` | SET_COLOR | 1 word。bit5:0がCLUT index、上位の予約bitは0 |
| `0x10` | LINE | 5 words。続く4 wordは始点X、始点Y、終点X、終点Y |
| `0x11` | RECT | 5 words。続く4 wordは左上X、左上Y、右下排他的X、右下排他的Y |
| `0x12` | TRIANGLE | 7 words。続く6 wordは頂点1～3それぞれのX,Y |
| `0x13` | GLYPH | 4 words。続く3 wordはUnicode BMP code unit、X、Y |
| `0x14` | SCREEN_FILL | 1 word。現在の`RESOLUTION`の描画plane全体を現在のCLUT色で塗りつぶす |
| `0x15` | ELLIPSE | 5 words。中心X、中心Y、X半径、Y半径。輪郭を描く |
| `0x16` | FILL_ELLIPSE | 5 words。同じ引数で内部を塗りつぶす |
| `0x17` | BLIT | 6 words。header bit23:16は階調数N(1〜64)、bit15:0は0。続く5 wordは複写元VRAM byte offset、`高さ<<16 \| 幅`、複写元stride(byte)、先X、先Y |
| `0xFF` | NOP | 1 word。予約・整列用 |

`GLYPH`の第2 wordはBMP code unitを格納し、bit31:16を0とする。第3/第4 wordはglyph左上pixelのsigned 16-bit X/Yで、各wordのbit31:16を0とする。glyph rowはVDP PCGと同じ読み取り専用GNU Unifont + Jiskan16 BMP CHR ROMを参照する（配置とfallbackはVDP仕様を参照）。現在の`SET_COLOR`色を前景色として使い、0-bitは透明、1-bitは前景色で描く。画面外pixelはclipする。8×16 glyphは16×16 slotの左側8 pixelを使う。未収録code unitとsurrogateはU+FFFD glyphを使う。描画は既存spriteの後、FIFO順に行う。

`BLIT`はINDEX8面専用で、VRAM上の8-bitアルファ画像（1画素1 byte、行間は複写元stride）を描画面へ複写する。アルファ0の画素は書かず、それ以外は現在の`SET_COLOR`色Cをramp先頭として、画素値`a`に対し index = C + ((a × N) >> 8)（0〜N-1段）を書く。N=1なら単色マスク（a≥1でC）になる。ramp（C〜C+N-1）はCLUTに用意するのが呼び出し側の責任で、C+N>256、N=0または64超、幅・高さ0、stride<幅、複写元がVRAMを超える、RGBA8888面のときはFIFO_ERRORにして6 wordを消費する。先座標はsigned 16-bitでclipされる。複写元はVRAMの任意の位置でよい（描画面と重なる場合は行単位で読み出してから書く）。RTLのSGCには未実装で、`gpu_timing`の所要は見積もり（setup 8 + clip内の画素数）である。

座標payload wordはbit31:16を0、bit15:0をsigned座標とする。三角形は各整数座標位置をsampleし、辺を含めて塗りつぶす。RECTで右下座標が左上以下の場合、または三角形の全頂点が一直線上の場合は何も描かず、FIFO_ERRORを記録する。未定義opcode、予約bit違反、コマンド途中でのFIFO clearはFIFO_ERRORをstickyに記録する。既知opcodeの不正コマンドはそのopcodeの宣言word数を消費し、後続の解釈を継続する。長さを定義していないopcodeはheader 1 wordのみを消費する。

FIFOにコマンド途中までしか届いていない場合、その先頭wordと後続wordを保持し、完全なコマンドになるまで待つ。コマンド投入はSET_COLORを含めFIFO順に処理される。描画コマンドは単一の現在色を使い、出力GPはOUTPUT_GP設定に従う。LINEは両端を含む整数 Bresenham 線分、RECTは左上を含み右端・下端を含まない矩形、SCREEN_FILLは現在の解像度の全描画planeの不透明色塗りつぶしとする。spriteとFIFOプリミティブのclip境界も現在の`RESOLUTION`に従う。

### 円・楕円の画素規則

中心はsigned 16-bit、半径は0..32767。いずれもword上位16 bitは0。
半径のbit15が1の場合はFIFO_ERRORにし、その5語を消費して後続を処理する。
両半径を等しくすると円になる。ヘッダのbit23:0は0。

半径が正のとき、各整数画素について `dx=x-cx, dy=y-cy` とし、
`F = dx²*ry² + dy²*rx² - rx²*ry²` が0以下なら塗りつぶし領域に含む。
輪郭はその領域内で、上下左右の少なくとも1画素が領域外となる画素。
隣接画素の判定はclip前の楕円に対して行い、画面端に人工的な輪郭を追加しない。
浮動小数点、アンチエイリアス、半画素sampleは使わない。

片方の半径が0なら中心±もう片方の半径の両端を含む線分、両方0なら中心の1点。
画面外は捨てる。現在のCLUT色を実行時にRGBAへ確定し、不透明で既存画素を上書きする。
libsgcは `cpt_sgc_ellipse` / `cpt_sgc_fill_ellipse` を公開する。
中心は他の描画APIと同じくsigned 16-bitへclampし、範囲外の半径はBAD_ARGでqueueしない。

## 8. VRAM共有と同期

SGCはVDPと同一のVRAM（8〜128 MiB）を共有する。SAT/pattern readはVDP VRAMの相対offsetを用いる。SATは実装容量によらず先頭4 MiB内に置く（末尾が4 MiBを越えると設定エラー）。patternは実装容量内に置ける。CPUが描画中に属性やpatternを書き換えた場合、次に評価する画素から新しい値を参照する。エミュレータはフレーム取得時にスプライト一覧を読む実装でもよいが、その場合は変更が次フレームから反映される差を実装上の制約として明記する。

## 9. 初版に含めない機能

任意角度回転、fractional scale、sprite collision、line limit/flicker、per-sprite alpha/blending mode、複数GPへの同時出力は予約または別仕様とする（BitBltはDMACが行う）。将来拡張でも既存entryの予約byte/bitを再利用する場合は、feature/version識別を追加してから有効化する。
