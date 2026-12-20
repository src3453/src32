---
name: linux-xserver-sgc
description: Xsgc, an X server (xorg-server 21.1 kdrive+EXA) on /dev/sgc for SRC32 Linux — design, build, the pitfalls, and what is left for Motif/CDE
metadata:
  type: project
---

**状態**: Xsgc は動く（`tools/linux/x11/`、README に手順）。`xtest`（Xlib の自己テスト: PseudoColor、塗り、線、文字 `fixed`、CopyArea、Pixmap、XGetImage での読み戻し）が通り、`xevents` でキーボード（`ab` が keycode 38/56）、マウス移動・ボタン・ホイールも届く。Motif／CDE は未着手（README の「Not done yet」）。

## 設計（なぜこうしたか）
- **xorg-server の kdrive + EXA に DDX `hw/kdrive/sgc` を足した**（`meson` の `xephyr` オプションを借り、`subdir('ephyr')` を `subdir('sgc')` に差し替える）。ゼロから X を書くより、XKB・RENDER・拡張が揃うので Motif/CDE へ近い。Xorg の DDX は dlopen と PCI が前提で musl 静的に合わない。
- **画面は pool の INDEX8 面 1 枚**。表示面（既定 0x658000）は mmap できないので、カーネルに `SGC_IOC_SET_DISPLAY`（pool の面を表示）を足した。CPU（fb）も SGC の FIFO も見えている面へ直接描く。
- **EXA は `EXA_OFFSCREEN_PIXMAPS` が必須**（21.1 では pixmap の private key をそのときだけ登録するので、flags=0 だと `dixGetPrivateAddr` の assert で死ぬ）。pool の残り（約 1.4 MiB）が pixmap 置き場。SGC の高速化は `RECT`（PolyFillRect・solid span・背景）だけ。SGC はコピーできない（BitBlt は DMAC の仕事）ので CopyArea は fb。
- **SGC の index 0 は透明**。X の pixel 0 を誰にも渡さないため、PseudoColor の colormap 生成時に pixel 0 を private の黒として確保する（`AllocPrivate`、`fShared=FALSE`）。`AllocColor` の `*pPix` は探索開始位置なので必ず 0 で初期化する（未初期化だと黒が 6 番になった）。黒・白は 1・2。
- **カーソルはソフトウェア**（mi）。SGC スプライトは FIFO 面の下なのでカーソルにならない。

## 落とし穴
- **カーネル**: AF_UNIX が必要。`CONFIG_NET` と `CONFIG_UNIX` だけでは `__reqsk_free` が未定義でリンクできず、`CONFIG_INET` も要る。defconfig を変えたら `make cpt32_defconfig` を手で（`build.sh` は `.config` があると再実行しない）。
- **SRC32 バックエンド**: `floor ceil rint round trunc fmax fmin`（と f 版）が `unsupported library call operation` でクラッシュする。`musl/src32-cc` が `-fno-builtin-*` で libm 呼び出しに逃がす。根本はバックエンド。
- **meson の static_pic**（`-fPIC`）で pixman が `branch offset out of range`。cross file で `b_staticpic = false`。
- `input_event`: musl の `struct input_event` は 24 byte だがカーネルの read は 16 byte（32 bit 時刻）。DDX は自前の 16 byte 構造体で読む。
- libX11 を `--disable-xkb` で作ると xkbcomp がリンクできない（`XkbAddGeomOverlay`）。xkbcomp の static リンクは `LIBS="-lxcb -lXau"` が要る。
- ホストに pkg-config、pip、sudo がない: pkgconf と meson（zip のまま `python3 meson.py`）と ninja を `fetch.sh` で自前に用意。フォントと XKB は `apt-get download` した deb を `dpkg -x` するだけ（root 不要）。fonts.dir は PCF の FONT プロパティから `mkdata.py` が書く。
- xkbcomp はゲストで走る（XKB データの部分集合 約 1 MB を同梱）。keysym の XF86 警告が出るが致命的ではない。
- WSL のスクリプトは CRLF にしない（Windows の python で書くと CRLF になる。`sed -i 's/\r$//'`）。

## 文字の BLIT（`ddx/sgc/sgctext.c`）
- EXA の `exaOps` を複製して `PolyGlyphBlt`/`ImageGlyphBlt` を差し替え、`pScreen->CreateGC` を包んで `pGC->ops` を差す（EXA の CreateGC が `&exaOps` を入れた直後）。条件外（clip が文字列を横切る、alu≠copy、塗りが solid でない、VRAM 外の pixmap）は `ExaCheck*` で fb へ。
- BLIT は 8bit alpha の面を現在色で描く（N=1 なら alpha>0 で色 C）。グリフの 1bpp を 0/255 のバイトへ一度だけ展開し、pool 末尾の atlas（192 KiB、EXA の `memorySize` から除く）に置く。キャッシュのキーは glyph bits のアドレスと FNV チェックサム（フォントを閉じて別のを同じアドレスに読んでも取り違えない）。atlas が満ちたら sync して全消去。
- 検証: 同じ文字列を GXcopy（BLIT）と GXxor（fb）で描いて画素単位で一致（xtest）。ホストの testbench では BLIT は同期実行。実機（RTL）の SGC は BLIT 未実装（仕様 §7）なので、FPGA では使えるようになるまで fb へ落とすスイッチが要る。
- **座標**: ウィンドウ描画は `pDraw->x/y` と `-pixmap->screen_x/y` を足す。clip は `RegionContainsRect(pCompositeClip, bbox) == rgnIN` のときだけ（BLIT は 1 矩形にしか clip できない）。

## 未実施・次
README の一覧どおり: 文字（BLIT のアトラス）・線・多角形の SGC 化、DMAC BitBlt での CopyArea、MIT-SHM、libXt/Xmu/Xpm/ICE/SM、Motif（libXm、mwm）、CDE。実機（FPGA）では FIFO が非同期なので `WaitMarker` の待ちが効く経路を実機で確かめる。VT のキーを X が奪う（`KD_GRAPHICS`、`K_OFF`）のも未。
