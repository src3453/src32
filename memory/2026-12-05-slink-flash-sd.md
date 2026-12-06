# SLINK ビットストリームの Flash 書き込みと SD 書き込み (2026-12-05, Tang Console 138K)

## Flash と SD: 完了

- `src32-sv/build/foundation-slink-p3/.../soc_top.fs`
  (sha256 `3f8eaf80…affd67da`) を `program_foundation.py flash` で書き込み。
  Program and Verify 成功。`reload` で Flash から起動した。
- 32 GB カード (62,410,752 セクタ) に
  `target/foundation-fpga-slink-sd/foundation.img` (sha256 `bdd1e4c2…933450a`)
  を書き、読み戻し照合後、SD から Foundation シェルまで起動した。
- 上書き前の先頭 8 MiB は `target/foundation-fb0/foundation.img` と一致していた。

## 一度だけ起きた SD の誤動作 (再現せず)

- Flash 書き込み直後、同じカードが 15,955,968 セクタと認識され、全 LBA が 0、
  書き込みはエラーなしで残らなかった。旧ビットストリームでも同じ状態が続いた。
- その後 (カードは 32 GB のまま) 正常。再初期化 200 回と FPGA 再構成 6 回では
  再現せず。原因は未確定。FPGA の再構成ではカードの電源は切れないので、
  カード側の一時的な異常が有力 (推定)。
- SD が全 0 や想定外の容量に見えたら、カード交換や RTL を疑う前に挿し直しか
  電源の入れ直しをする。全 0 のセクタは CRC16 も 0 なので読み出しは通る。

## 未解決: SD ルートへの SLINK ファイル書き込みが遅く、切断する

- `test_slink_board.py COM7 --rounds 2` は端末、切り替え、900 文字、AUX の後、
  300 KB の往復 1 回目は成功 (書き込み約 2 KiB/s、読み出し約 23 KiB/s)。
  2 回目は 136,320 バイトで `link lost` (ホストは 5 秒無応答で切断)。
  ボードは動き続けた。以降の項目は SD ルートでは未実施。
- SLINK を使わない SD 上の `cp` (300,000 バイト) は 11.8 秒 (約 25 KiB/s)。
  RAM ルートでは SLINK 書き込みは約 11 KiB/s。
- 小分けの書き込みごとの SD 反映が原因の可能性があるが、未調査。

## BIOS `R` の大きな読み出しで受信が欠ける

- 連続受信は 8702 バイトまで正しく、その後まとまって欠落する (毎回同じ数値)。
  `sd_card.py` の既定 (1 MiB 単位) の読み出しと書き込み後照合は失敗する。
- 旧 UART と新 UART で数値が一致。到着時間は回線速度どおりなので、
  USB シリアル変換か PC 側の取りこぼしと推定 (線上の波形は未確認)。
- 回避: `sd_card.py ... --chunk-sectors 8` (1 回の受信 4 KiB)。
