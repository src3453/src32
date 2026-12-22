---
name: linux-disk-root
description: ルートをディスク（当時は ext2、現在は ext4）に置く Linux の起動イメージの配置と、DMA が Main RAM の先頭 16 MiB しか使えなかったエミュレータの不具合
metadata:
  type: project
---

`tools/linux/make-disk.sh [ROOTFS_LIST]` が initramfs なしのカーネル（`~/linux-src32-disk-build`）と ext4（2026-12-22 までは ext2、[[linux-ext4-root]]）を作り、`~/linux-disk/linux.img` に書く。配置は LBA0 ブートセクタ＋MBR、LBA1 ヘッダ、LBA2 カーネル、LBA 32768 からパーティション 1（[[linux-idc-boot-sector]] の続き）。起動時に RAM へ読むのはカーネルだけ。

- **root の指定はカーネルツリーの `cpt32.dts` の bootargs**（`root=/dev/idc0p1 rootwait rw`）。arch/src32 には CMDLINE_FORCE/EXTEND が無く、DT の bootargs が `CONFIG_CMDLINE` に勝つ。`/init` のある initramfs カーネルは `root=` を無視するので、自己テストと BusyBox の initramfs はそのまま。
- **DMA の 16 MiB 制限（修正済み）**: `bus.rs` が Main RAM の DMA 窓を 16 MiB に固定していて、`ram_mib` が 17 以上だと上のバッファへの転送が DMAC `ERROR_CODE=2`（IDC は 5）になった。症状は ext2 の「unable to read superblock」。窓は `memory_sizes[0]` に従う。**VRAM の DMA 窓はまだ 4 MiB 固定**（仕様は 8〜128 MiB）。
- rootfs のリストは initramfs と同じ gen_init_cpio 形式で、`boot/mkroot.py` が fakeroot の中で木を作って `mke2fs -d` する（WSL の e2fsprogs 1.47.0 は tar 入力に未対応）。
- ディスク root では devtmpfs をカーネルが先にマウントする（`DEVTMPFS_MOUNT`）。initramfs ではしないので、`inittab` は `mountpoint -q /dev ||` で分ける。
- `run.py` はディスクのコピーを使う。書き込みを残すには `--persist`。ゲストに fsck は無い。ext4 はジャーナルで復旧するが、直前の書き込みは失われうるので `poweroff` してから止める。
- **検証**: BIOS 起動で `/` が ext2 rw、2 回目の起動で書いたファイルが残る（pipeline）、scalar／cached で `md5sum /bin/busybox` がホストと一致。X11 の rootfs リスト、GUI（`cpt32`）からの起動、initramfs カーネルでの新しい `inittab` 行は未確認。
