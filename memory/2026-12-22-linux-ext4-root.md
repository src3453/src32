---
name: linux-ext4-root
description: Linux のディスクルートを ext2 から ext4 に変更した記録。btrfs を採用しなかった測定結果と、btrfs イメージを作るときの落とし穴
metadata:
  type: project
---

`make-disk.sh` のパーティション 1 は ext4（以前は ext2、[[linux-disk-root]]）。`CONFIG_EXT4_FS` は [[linux-swap]] と同じく `build.sh` が、initramfs なしのカーネルだけ有効にする。ext2 で作った古いディスクもそのまま起動する（種類は自動判定）。その場での変換はしない。

- **btrfs も動くが遅いので採用しなかった**（所有者の判断）。CDE ディスク、RAM 128 MiB、pipeline、各 1 回の測定。ext2 は使用中のディスクのコピーなので中身が少し違う。

  | キャッシュなし | ext2 | btrfs 4K ノード | btrfs 16K ノード | ext4 |
  |---|---|---|---|---|
  | 大きい実行ファイルの `cat`（約 28 MB、同じファイルを含む） | 4.37 s | 8.45 s | 8.35 s | 4.29 s |
  | `ls -lR /usr` | 4.48 s | 17.54 s | 7.89 s | 3.77 s |
  | 8 MiB の `dd` と `sync` | 7.81 s | 6.79 s | 6.70 s | 3.55 s |

- btrfs を再検討するとき: カーネルは `BTRFS_FS=y`、`RAID6_PQ_BENCHMARK=n` だけで起動する（Image は約 2.4 MB 増、XOR の速度測定で起動が 0.4 秒延びる）。**`mkfs.btrfs --rootdir` は fakeroot の所有者を見ない**（glibc の `nftw` が内部の stat を使うため、uid 1000 のまま書かれる）。`nftw` を `lstat` で書いた preload で直る。デバイスノードは rdev 0 で書かれる（`/dev` は devtmpfs が隠すので実害はない）。
- 測定時の注意: ゲストで `cat $F` の `$F` が空だと標準入力を待って止まる。
- **検証**: `SRC32_LINUX_DISK=<make-disk.sh の出力> python -m unittest test_disk_boot`（`tools/linux/boot` で）。scalar／cached／pipeline で書いたファイルが再起動後も一致。CDE ディスクでフロントパネルが出る。`sync` の後に書き込み、`poweroff` せずに打ち切ったディスクは次の起動で `recovery complete` になり、`sync` 済みのファイルは一致、`e2fsck -fn` は異常なし。
- 未確認: GUI（`cpt32`）からの起動、JIT。
