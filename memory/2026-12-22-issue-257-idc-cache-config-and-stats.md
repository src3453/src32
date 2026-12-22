# IDC: ホスト側キャッシュの設定（LRU/LFU）とデバッグ画面の統計

- 設定は `disk` 要素ごとの `cache_size_mib`（1〜65536、既定 64）と `cache_strategy`（`lru`／`lfu`、既定 `lru`）。仕様は spec_IDC §7。実装は `src/devices/pec/idc/block_cache.rs`。
- LFU の落とし穴: 先読みしたばかりのブロックは使用回数が 0 なので、そのままでは使う前に追い出される。新しい 8 ブロックは追い出さない（最小の 1 MiB は 16 ブロック）。使用回数は、同じブロックへの連続アクセスを 1 回と数え（セクタ単位で数えると、順次読みのブロックが 128 回になる）、容量分を追い出すごとに半減する。
- 統計（`stats.rs`、`Idc::debug_info`、`src/debug_disk.rs`）のヒットの定義は、コマンドごと・ブロックごとに 1 回。「前に使ったブロックがあった」だけを hit とし、先読みが間に合った初回の使用は read ahead、ホストを待ったものは waited と分ける。セクタ単位で数えるとヒット率は 99% 以上になり意味がない。先読みの返事はチャネルに溜まるので、判定の前に `try_recv` で受け取る。
- 時間は 2 種類ある。Guest の行はゲスト時間（IDC のクロック、48 MHz）、Host と Emulation stopped は実時間。Guest の時間が長いだけなら、`access_latency_ms` と `transfer_rate_bytes_per_second` の設定どおりのことが多い（`Configured medium` の割合で分かる）。
- 例: Linux の起動（15 ms・8 MB/s、WSL 上のイメージ）では READ の平均が 17 ms、媒体の設定が 99.5%、ホスト待ちによる停止は合計 17.5 ms だった。ホスト側にはほぼ余地がない。
- 起動時間の比較は、同じマシンの負荷で 2 倍近く揺れる。新旧のバイナリを交互に走らせて比べる。
- 検証: `cargo test --lib idc`、`cargo test --test idc_yaml_config --test idc_halt_bulk`、`cargo test --bin cpt32 debug_`。
