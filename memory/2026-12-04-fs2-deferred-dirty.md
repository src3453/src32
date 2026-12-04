# FS2 の DIRTY 遅延解除（spec_FS2 §9.1）

- 契約: 実装は DIRTY=0 の永続化を遅らせてよい。成功した操作の後も DIRTY=1 を保持し、無更新の一定時間、保持開始からの上限時間、sync、unmount のいずれかで解除する。保持中の操作は DIRTY=1 の書込を省く。データとメタデータは write-through のままで、変わるのは「成功した操作の直後は DIRTY=0」の保証だけ。保持中の電源断では整合した媒体でも DIRTY=1 が残り、次の mount で fsck が要る。
- 実装: `fs2_vol` の `defer_clean`（有効化）、`clean_due`（解除待ち）、`changes`（更新回数）。`end_change` は `defer_clean` なら `clean_due=1` にして `clear_dirty` を呼ばない。suspect になった操作は `clean_due=0`（失敗後は DIRTY=1 を維持する従来の規則を壊さない）。`fs2_settle` が DIRTY=0 を書き、`fs2_sync` は `fs2_settle` を返す。failed のボリュームでは `FND_E_IO`。
- fs サービス（`foundation/fs/main.c`）: ディスク上の FS2 だけ `defer_clean=1`（RAM の tmp は即時解除のまま）。`SETTLE_IDLE` 2 tick（20 ms）、`SETTLE_MAX` 50 tick（500 ms）。`settle_timeout()` が `FND_TIME_TICK_LO` から期限を計算して受信の `timeout` に入れ、期限が来たら全マウントを settle する。recv の timeout 単位は 10 ms tick。
- 効果（`bench_disk`、HDD、48 MHz tick）: IDC コマンド 511 → 375、superblock 書込 150 → 14。write-4k 61.4M → 44.3M、overwrite 60.6M → 43.5M、write-512 58.1M → 41.0M、create 54.8M → 38.9M、delete 31.7M → 24.3M。ベンチ終了時の superblock flags は 0、最後のコマンドは LBA 1 への書込。
- テスト: `foundation/tests/fs` の `test_deferred_dirty_clear`（保持中は DIRTY=1、追記 4 書込、settle 1 書込・2 回目は 0、ST_SYNC で解除、IO 失敗注入後は settle 失敗で DIRTY=1）と `test_deferred_dirty_clear_on_unmount`。ホスト側は `host_defer_clean`／`host_settle`。disk・shell（VM／nommu）のテストは遅延解除込みで全通過。
- 注意: テストやツールでディスクイメージを検査するときは、保持時間内に終了すると DIRTY=1 が残りうる。fsck を前提にしたテストで DIRTY を見る場合は sync か十分なフレームを回してから。
