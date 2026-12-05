# SLINK ビットストリームの Flash 書き込みと SD 書き込み (2026-12-05, Tang Console 138K)

## Flash: 完了

- `src32-sv/build/foundation-slink-p3/.../soc_top.fs`
  (sha256 `3f8eaf80…affd67da`) を `program_foundation.py flash` で書き込み。
  Program and Verify 成功。`reload` で Flash から再構成し BIOS monitor に到達。

## SD: 未完了 (挿さっているカードに書き込めない)

- カードは 15,955,968 セクタ (8 GB)。10 月の記録の 32 GB カードとは別。
- 抽出した 9 箇所の LBA と先頭 8 MiB はすべて 0。
- `w` (バースト) と `W` (1 セクタ) はエラーなしで返るが、読み戻すと 0 のまま。
  `test_sd_board.py` は LBA 0 の最初のパターンで失敗。
- 10/31 の `build/foundation-btfnt` を SRAM に載せても同じ。今回の
  ビットストリームが原因ではない。カードか接触の問題と推定 (未確認)。
- 次: カードを挿し直すか交換し、`test_sd_board.py` が通ってから
  `foundation-fpga/target/foundation-fpga-slink-sd/foundation.img`
  (sha256 `bdd1e4c2…933450a`) を書く。SD 起動と SD 併用時の SLINK は未確認。

## BIOS `R` の大きな読み出しで受信が欠ける

- 連続受信は 8702 バイトまで正しく、その後まとまって欠落する (毎回同じ数値)。
  `sd_card.py` の既定 (1 MiB 単位) の読み出しと書き込み後照合は失敗する。
- 旧 UART と新 UART で数値が一致。到着時間は回線速度どおりなので、
  USB シリアル変換か PC 側の取りこぼしと推定 (線上の波形は未確認)。
- 回避: `sd_card.py ... --chunk-sectors 8` (1 回の受信 4 KiB)。
