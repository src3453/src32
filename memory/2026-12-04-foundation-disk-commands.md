# Foundation のディスク IDC コマンド削減（追記の末尾 block、disk キャッシュ窓）

- 調べ方: `Idc::execute_command` に一時的に `eprintln!`（cycle、command、LBA、count）を入れ、`bench_disk` を回して LBA 列を見る（コミットしない）。この image では LBA 1 = superblock（DIRTY）、4100 = bitmap、4114 以降 = inode 表、9xxx = データ。HDD は 1 コマンド約 10.5 ms なので、ゲスト時間はほぼコマンド数で決まる。
- 追記（新しい block が要る write）は、`chain_extend` が旧末尾 block に連結を書き、続けて `write_existing` が同じ block に payload を書く 2 回だった。`chain_extend` が末尾 block の payload も同じ書込に入れ、`file_write` は `write_existing` の範囲から末尾 block を外す。新 block の初期化と bitmap の永続化は先に済んでいるので §9.1 の順序は保たれる（spec_FS2 §9.1 に 1 文追記）。512 byte 追記は 7 → 6 コマンド。残る 6 つ（DIRTY=1、bitmap、新 block、末尾、inode、DIRTY=0）は契約上必要。
- 隣接する「末尾 block + 新 block」を 1 コマンドにまとめるのは不可: コマンド内の永続化順は規定されないので、連結が初期化より先に残りうる。
- disk サービスのキャッシュ窓を 4 → 8（512 KiB）。create／delete は superblock・bitmap・inode・ディレクトリ・データの 5 か所以上を触り、4 窓の LRU では毎回 64 KiB 窓を読み直していた（1 回 24.5 ms）。Tang Console（RAM ディスク）は `-D DISK_CACHE_WINDOWS=4u` で従来どおり。`foundation/tests/disk_cache` は 4 窓前提の計数なので同じ define でビルドする。
- 効果（ゲスト 48 MHz tick、HDD、`bench_disk`）: delete-8-small 69.7M → 31.7M、create-8-small 66.9M → 54.8M、write-512-chunks 67.3M → 58.1M、write-4k-chunks 69.5M → 61.4M、overwrite 68.3M → 60.6M、exec-uxn-again 14.0M → 8.3M。IDC コマンド 619 → 511。
- テスト: `foundation/tests/fs` の `test_append_writes_the_old_tail_once`（書込回数 6 と内容、途中から書いて末尾を越える write、remount 検査。変更前は 7 で失敗）。`CC` は MinGW gcc（`/c/msys64/mingw64/bin/gcc.exe`、PATH にも mingw64/bin を足す）。既存の失敗 `test_root_listing_reserved_names_once` は変更前から。
- 次の候補（契約変更が要るので未実施）: DIRTY=1/0 を操作ごとでなく連続操作の間は保持して遅延解除すれば、1 操作 2 コマンド減る。ただし §9.1 の「成功した操作の後は DIRTY=0」が崩れ、電源断後に fsck が要る範囲が広がる。
