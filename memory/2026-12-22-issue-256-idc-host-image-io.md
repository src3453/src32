# IDC: ディスクイメージの先読みと I/O スレッド

- 症状: ディスクアクセス中に GUI がもたつく。原因は、セクタごとの 512 byte の同期 I/O をエミュレーションのスレッドでしていたこと。イメージが `\\wsl.localhost\...` にあると 1 回 190〜350 µs かかる（ローカルの NTFS は 2〜4 µs）。以前の IDC の高速化（`2026-12-04-idc-dma-bulk.md`、`2026-12-21-relaxed-idc-window.md`）はローカルのイメージで測っていたので見えなかった。性能を調べるときは、まず `config.yaml` の `image` の置き場所を見る。
- 実装: `src/devices/pec/idc/host_image.rs`。I/O スレッドは要求を順番に処理するので、書込みの後に出した読み込みは新しい内容を返す。この順序に頼っているので、スレッドを増やしたり読み込みを追い越させたりしない。
- 契約（spec_IDC §5）: WRITE の DONE はホストのファイルへの反映が済んでから立てる（`Drive::flush`）。DONE の後に書込みエラーが分かる形にしない。エラーや ABORT で終わるときも `finish_error` が flush する。失敗したらキャッシュを全部捨てる（ファイルにない内容を持つため）。
- ゲストの時間は変えない。キャッシュにないブロックは、その場で待つ（ゲスト時間に載せると結果がホストの速さに依存する）。
- キャッシュがあるので、実行中にホスト側からイメージを書き換えても見えないことがある。同じイメージを 2 つの slot に割り当てた場合も同じ。
- `.cpt32pkg` の COW は対象外（書込みごとに `sync_data` する契約は `spec_COW.md`）。
- 検証: `cargo test --lib idc`、`cargo test --test idc_halt_bulk`、`foundation/tests/disk`。速度は `TMP` を WSL の directory にして `idc_bench`。数値は `doc/emulator-performance-plan.md` の 2026-12-22 の節。
- testbench の `--type` は、Linux のコンソールでは 1 回 128 文字くらいで入力が途切れた。長いコマンドは複数の `--type` に分ける。
- Linux のイメージのハッシュは同じバイナリでも実行ごとに変わることがある。内容の確認はゲストとホストの MD5 と `e2fsck -fn` で行う。
