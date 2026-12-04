# SLINK（UART 多重リンク）の仕様起草

- 仕様は `doc/spec_SLINK.md`（起草のみ、実装なし。§14 に未決定事項）。console／LOG／CNET／MONITOR／FILE／AUX を 1 本の UART で多重化する。起動時は現行の互換 UART モードで、切り替えコマンドを受けたときだけ SLINK モードに入る（2026-12-04 ユーザー決定）。
- 前提となるハードウェア制約: PeC UART の受信 FIFO は 16 byte で黙って捨てる、IRQ は未配線、Foundation は 100 Hz ポーリング。CNET の 1048 byte フレームを受けるには受信 FIFO 4096 byte 化が必須。
- このブランチには CNET／L3P／CFP がない。上流 `~/remote/src32` main の `doc/spec_NET*.md` が参照元で、上流の main は変更しない。
- FILE チャネルは CFP のメッセージをそのまま使い、ボード側がサーバーになる。
- BIOS は単一の処理なので、SD 操作中はキープアライブを返せない。ホストの切断判定を延ばす規則がある（§5.1・§9）。
- 互換モードの BIOS は `0x00` で区切られたまとまりを実行せず捨てる。リセット後に残った SLINK のバイトが `W`（SD 書き込み）として実行されるのを防ぐ意図なので、外さない。
