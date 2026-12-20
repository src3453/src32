---
name: linux-vpu-sgc-design
description: SRC32 Linux の VPU/SGC ドライバ方針（DRM か専用 misc か）と、Foundation の libgl を Linux で再利用する案。未実装の設計メモ
metadata:
  type: project
---

**状態: VPU の `/dev/vpu` と Linux 版 libgl は実装済み・検証済み、SGC（`/dev/sgc`、libsgc）も実装・検証済み（末尾の「SGC」）。** 実装メモは末尾の「実装した VPU ドライバ」。

## 事実
- VPU は MMIO 0x80030000（ID/STATUS/CONTROL/FIFO_DATA 0x2C、IRQ_ENABLE あり）、SGC は 0x80010000（FIFO_DATA 0x20、FIFO 256 語、IRQ なし）。どちらも VRAM（VDP と共有）を直接指す。**VPU の頂点・テクスチャは CPU がヒープへ書いた VRAM 上のデータ**で、VRAM は VDP の ioremap 領域（fb ドライバとレジスタ／VRAM の領域を分けて持っている。[[linux-vdp-fb]]）。
- Foundation の `/dev/vpu` はカーネルが検査してから FIFO へ流す（番地を VRAM offset に直す、ヒープ範囲チェック、OUTPUT_GP/RESOLUTION/ターゲットはドライバ専有）。**libgl はデバイスに `fnd_vpu_*` の約 9 関数でしか触れない**（`submit` `upload` `wait_idle` `heap_write` `set_rect` `set_resolution` `set_double_buffer` `flip` `get_info` `get_status`）。GL の状態・行列・VSI 生成・GLSL コンパイラ（`glsl*.c` は libc/OS 非依存でホスト C コンパイラでもテスト済み）は純 C。
- libsgc（`foundation/lib/sgc`）は `/dev/sgc` と `/dev/fb0` に `fnd_sgc_submit`／`fnd_fb_clut_write` で書く 229 行の FIFO フィーダ。

## 方針（推奨）
1. **ドライバは DRM ではなく、まず 1 つの misc/char デバイス群**（`/dev/vpu`、`/dev/sgc`）にし、Foundation の `/dev/vpu`／`/dev/sgc` の ioctl と検査規則（spec_Foundation_API §9.9）をほぼそのまま移す。DRM/KMS＋Mesa は VSIv1/2 のシェーダ ISA へ NIR バックエンドを書く話になり、コストが桁違い。libgl が既にあるので不要。
2. 検査はカーネルに残す（ユーザーから FIFO へ素通しにしない）。ヒープは VDP の VRAM 領域のうち Foundation と同じ `[0xA00000, 末尾)`／`[0x180000,0x200000)` を `reserved-memory` 相当で VDP fb/PCG と衝突しないよう DT に書く。VRAM は `mmap` できるようにし、`VPU_HEAP_WRITE` の代わりにユーザー空間が直接ヒープへ書ける形も検討（テクスチャの転送が速くなる。ただしバス待ちがあるのでワード単位）。
3. **表示面の所有者は 1 つに決める**: fb（320x240 RGB555 ビットマップ）と VPU（RGBA8888、DISPLAY_BASE）と SGC（面）は VDP の GP を取り合う。fb と同じく「open 中だけ GP とモードを借り、最後の close で戻す」を踏襲し、VPU/SGC は GP を `OUTPUT_GP` で分ける（PCG コンソールは GP の下に残る）。
4. **IRQ**: VPU は IRQ_ENABLE があるので DONE で wait_idle を割り込み化（`wait_event`）。SGC は IRQ なし（実行は FIFO の最後の語で即完了）なので busy は見ない。VSync は IRQ0 を `FB_WAIT_VSYNC`／flip 待ちに使う（fb 側に未実装）。
5. FIFO への書き込みは DMAC に任せられる（VPU 仕様 §6.2、DMAC は固定宛先。[[linux-dmac-dmaengine]] の slave 経路を VPU FIFO_DATA 宛先に拡張）。ただし 4096 語の FIFO を PIO で埋めるのと DMA の割り込みオーバーヘッドは、IDC の経験（bounce は逆効果）から**測ってから**決める。最初は PIO。

## libgl の再利用（推奨: 移植層を差し込む）
- libgl を WAL ではなく **musl 向けの静的ライブラリ `libgl.a`** として `--wax4`/`--import-wal` なしで再ビルドし、`fnd_vpu_*` を実装する薄い `fnd_vpu_linux.c`（ioctl/mmap/poll）に差し替える。musl は静的のみなので WAL の動的リンクは不要。
- 先に直す必要がある点: ① `fgl_context` が `fnd_handle`、`FND_FOREVER`、`fnd_call(fnd_console())` に依存（`fndgl.c` のコンソール画面モード切り替えは Linux では fb/VT の仕事なので除く）。② `<GL/gl.h>` の float を bit 列で渡す inline 層は WAL ABI の制約なので、静的ライブラリなら通常の `float` 引数に戻せる（`fgl_*` export の二重化をやめられる）。③ big-endian の確認（VPU の頂点は F32、コマンド語は big-endian で SRC32 そのまま。ホストで通るテストは保証にならない）。
- ビルドは `tools/linux/musl/src32-cc` に libgl のソース一覧を足すだけ。GLSL コンパイラはスタック 32 KiB と最大約 2.25 MiB のヒープ（malloc）を使うので、Linux では素直に malloc に置き換える。
- 検証: `foundation/tests/gl` を Linux 用に写すのではなく、`gldemo` 相当の小さな C を `init/` に足し、`--dump-framebuffer`（VPU 面）で画素比較する。Foundation で同じ画像が出ることを期待値にする。

## 順序
1. DT に vpu/sgc ノードと VRAM ヒープ、`cpt32-vpu.c` で `STATUS` 読み取り＋`SOFT_RESET`＋ ioctl の `SUBMIT`／`WAIT_IDLE`／`INFO`。
2. ヒープ `mmap` と v2 コマンドの検査（Foundation の検査コードを移植）。
3. `fnd_vpu_linux.c` ＋ libgl.a、`gldemo`。
4. SGC は fb と同じ get/put の `/dev/sgc`（FIFO write のみ）＋ libsgc を同様に静的ライブラリ化。SGC 単体は 229 行なので最初でも良い。
5. IRQ と DMA は計測後。

## 未確認
- 実機のコヒーレンシ（CPU がヒープへ書いた後に VPU が読む順序。L1 は write-through か）、fb/VPU/SGC の GP 競合の実機挙動、Linux 側の VRAM 領域を `ioremap_wc` 相当にできるか。

## 実装した VPU ドライバ（`drivers/misc/cpt32-vpu.c`、カーネルツリー ~/linux-src32 の src32 ブランチ）
- 構成: misc デバイス `/dev/vpu`（単一 open）、uapi `cpt32_vpu.h`（`VPU_IOC_INFO/STATUS/RESET/WAIT_IDLE/SET_OUTPUT/SET_RESOLUTION/SET_DOUBLE_BUFFER/FLIP/SET_RECT`）、`mmap` でクライアントヒープ（`pgprot_noncached`）、DT は `vpu@80030000` と `vram-size`（既定 8 MiB。ヒープの位置と目標面の検査に使う。BMC からは読まない）。
- Foundation の `vpu.c` の検査（`command_length`、`relocate`、`texture_bytes`、`layout_check`）をそのまま移した。**Foundation の `VPU_WRITE_PART` は不要**: write が上限 1024 語の kernel バッファ（CHUNK）で処理し、アップロード系（0x17/0x1A/0x20/0x22）だけは write をまたげる（`part_left`）。それ以外のコマンドが write の途中で切れると EINVAL。
- 検証（`tools/linux/init/vputest.c`、testbench pipeline、PASSED）: 情報、二重 open が EBUSY、ヒープ mmap の書き戻し、`SET_TARGET` と `DRAW_V2`（属性配置なし）の拒否、奇数長の拒否、分割アップロード、clear＋v1 三角形、二重バッファで裏面に描いて flip、STATUS にエラーなし。`--dump-framebuffer` で flip 後の背景（緑）と三角形（マゼンタ）の画素が一致。
- **落とし穴**: ① musl の `<sys/ioctl.h>` と kernel の `_IOC` が衝突警告を出す（値の並びは同じで害なし）。② `src32-cc` は `.c` を直接渡すとリンク時に無視するので、`-c` でオブジェクトにしてからリンクする。③ ヘッダは `make headers_install INSTALL_HDR_PATH=~/linux-src32-build/usr` で入れ直す。④ VDP のモードは fb と同じ方式で奪うので、fb と同時に open しない（復元順が壊れる）。
- 未実施: v2（`DRAW_V2`、シェーダ、`SET_TEXTURE`）の実描画、640x480、`SET_RECT`、IRQ 化、DMA、scalar/cached CPU、複数プロセス。

## Mesa（調査結果）
この環境に Mesa を載せる前提が揃っていない: musl の sysroot に C++ 標準ライブラリがない（GLSL/NIR と llvmpipe は C++）、meson・ninja・mako がない、musl は静的のみで `dlopen` がない（Mesa の EGL/GBM/ドライバ読み込みは動的前提）。ソフトウェアラスタライザの Mesa は VPU を使わないので、VPU ドライバの検証にもならない。VPU の検証は libgl（Linux 版 `libgl.a`）が適切。

## Linux 版 libgl（`tools/linux/gl/`）
- **libgl のソースは 1 行も変えていない。** 設計メモの「libgl.a にして `fnd_vpu_*` を差し替える」より簡単な線があった: libgl が触る libfnd は `fnd_call`（`<foundation/vpu.h>` の inline はすべてこれ経由）、`fnd_file_open`/`fnd_close`、`fnd_mem_alloc/free`、`fnd_console` だけ。`shim/foundation/fnd.h` で本物の `fnd.h` を隠し（`api.h`・`ipc.h`・`errors.h` は定数だけなので本物を使う）、`fnd_linux.c` が `fnd_call` の op（`ST_WRITE`、`WRITE_PART`、`GET_STATUS`、`WAIT_IDLE`、`FLIP`、`SET_RECT`、`GET_INFO`、`HEAP_WRITE` ほか）を write／ioctl／ヒープ mmap へ写す。WAL の float ABI の inline 層（`fgl_*`）もそのまま静的リンクで通る。
- **検証**: `gldemo`（`foundation/bin/gldemo.c` をビルド時にコピーして shim の `cmd.h` で本物の `cmd.h` より優先させる。`#include "cmd.h"` は同じディレクトリを先に探すため、コピーしないと shim が効かない）の `-t`（固定機能: 表示リスト、深度、ブレンド、アルファテスト、頂点配列テクスチャ、線・点、ライト付き立方体）と `-s`（GLSL ES）が `gldemo: ok`（GL エラー 0、デバイスエラー 0）で、`--dump-framebuffer` の画素が `foundation/tests/gl/test_gl.py` と同じ検査（`check_picture.py`）を通った。RAM 64 MiB、pipeline CPU、VRAM 8 MiB。
- **まだ**: VSync 待ち（`/dev/fb0` を開くと VDP のモードを奪うので `fnd_file_open` は NOT_FOUND を返す。fb ドライバに VSync の ioctl か割り込み待ちを足す）、`FNDGL_HIGH`（640x480）、`FNDGL_DITHER`、回転する立方体のループ（対話モード）の実機確認、scalar／cached CPU、`FND_E_WOULD_BLOCK` の意味（Linux の write は FIFO が満ちるとブロックして待つので、Foundation の `fnd_vpu_submit` の再試行は起きない）。

## SGC（`drivers/misc/cpt32-sgc.c`）と共有の土台
- **ドライバ**: Foundation の `kernel/sgc.c` をほぼ 1 対 1 で移した。`/dev/sgc`（misc、単一 open）。write は FIFO の空きを待つ（O_NONBLOCK なら EAGAIN／部分書き込み）。ioctl はスプライト（`SPRITE_INIT`/`SAT_WRITE`/`PATTERN_WRITE`、SAT のパターン番地は範囲検査してパターン領域の基点を足す）、解像度、二重バッファ、flip、INDEX8、オフスクリーン target（ウィンドウ pool 0x240000〜0x3FFFFF だけ）、clip、pool 書き込み、**CLUT 書き込み（`SET_CLUT`、VRAM 0x12C00）**。Foundation では fb 側の仕事だった CLUT を、Linux では SGC に持たせた。
- **X サーバー向け**: `mmap` でウィンドウ pool を直接マップできる（INDEX8 の面やグリフアトラスを CPU で書き、FIFO の BLIT/矩形/線/三角形/楕円/グリフと、`SET_TARGET` でウィンドウごとの面へ描く）。DMAC の BitBlt（BMC）は未接続。X の 2D アクセラレーションはこの `/dev/sgc` が土台（fbdev 系 DDX から SGC コマンドへ写す設計は未着手）。3D は Mesa が載らないので libgl 直結で、標準の DRI/GLX にはつながらない。
- **共有**: `cpt32-vdp.c` が VDP のグラフィックスモード切り替えを参照カウントで管理（`cpt32_vdp_acquire/release`）。VPU と SGC を同時に open しても復元順が壊れない。fb ドライバはまだ自前（fb との同時 open は不可のまま）。`tools/linux/fnd/`（`fnd_linux.c` と `shim/foundation/{fnd,sys}.h`）を libgl と libsgc で共有。`/dev/fb0` は read 専用 open が NOT_FOUND（libgl が VSync を待たない）、write open は libsgc の `cpt_sgc_display_init` 用の代役（320x240 INDEX8 と報告し、CLUT を `/dev/sgc` に書く）。
- **検証**: `tools/linux/sgc/sgctest.c`（pipeline、PASSED）。raw 部（二重 open EBUSY、status の ID、pool mmap と POOL_WRITE の書き戻し、pool 外の書き込み拒否、4 の倍数でない write 拒否、RGBA 面での SET_TARGET 拒否）と libsgc 部（CLUT、スプライト、矩形・線・三角形・塗り楕円・グリフ、flush、デバイスエラーなし）。`--dump-framebuffer` の画素が `sgc/check_picture.py` と一致。VPU の共有ヘルパー化後も `gldemo -t` が通る。
- **落とし穴**: ① FIFO 描画は **スプライトより手前**（仕様 §5）。SCREEN_FILL でスプライトが隠れる。② `tools/linux/build.sh` は `.config` があれば defconfig を再実行しない。defconfig に CONFIG を足したら `make cpt32_defconfig` を手で。③ Windows の Python でテキストを書くと CRLF になり、WSL のシェルスクリプトが壊れる（`newline=''` で読み書きするか sed で直す）。
- **未実施**: INDEX8 面・オフスクリーン target・BLIT・flip・640x480 の実描画、DMAC BitBlt、IRQ、scalar/cached CPU。

## 対話用の BusyBox システム
- `tools/linux/musl/make-demo-rootfs.sh`: BusyBox 1.36.1（ash が `/bin/sh`、`/init` は busybox）に、`vputest`・`sgctest`・`gldemo`（libgl／libsgc を静的リンク）と `/etc/motd` を載せ、initramfs 付きの Image を作る（`make-rootfs.sh` に `EXTRA` で追加の cpio 行を渡せるようにした）。`build-busybox.sh` は作り直してある。
- 確認: UART のシェルで `echo $0`（`-/bin/sh`）、`ls /dev`、`sgctest | tail -2`、`vputest | tail -1`、`gldemo -s` を続けて入力し、すべて通った。起動ログに vpu・sgc・fb・idc・input・rtc・ALSA が揃って出る。
- 気づき: `/dev` に BSD 形式の `pty*`／`tty*` が 400 近く並ぶ（`CONFIG_LEGACY_PTYS`）。不要なら切る。`gldemo` は終了しない（`-t`/`-s` は絵を出したまま待つ）ので、続けて入力するコマンドはその後に実行されない。`/dev/idc0` はディスクを渡したときだけ出る。
