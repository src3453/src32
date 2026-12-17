# サブ CPU のシステム仕様（`doc/spec_SubCPU.md`）の設計判断

草案（未実装）。ISA は `doc/spec_CPU_u.md`（#239）。Issue は FPGA 専用 worktree の方針により作っていない。

## 決めたこと（と理由）

- **用途とタイミング精度:** メガドライブの Z80 のように、メインがビジーなときの音楽などの周辺制御を引き受ける。SGU の FIFO DAC は 2048 標本（約 43 ms）なので、要求精度は**ミリ秒**。サイクル精度は契約にしない。このためエミュレータは、メインの `cached-relaxed` の待機窓（最大 256 システムサイクル）単位でサブ CPU を進めてよく、メインの高速モードと JIT を止めなくてよい。
- **構成:** 専用 SRAM 64 KiB（0 ウェイト）＋BMC のマスター ID 8＋メインが設定する許可窓 8 個。一度「専用 SRAM とメールボックスだけ」の案も検討したが、サブ CPU が SGU などの周辺へ直接触れる必要があるため、バスマスター案に戻した。
- **命令 fetch は専用 SRAM だけ。** Main RAM から 12 MHz で fetch すると、SDRAM の 32 bit read（8 クロック）の帯域を使い切る。
- **許可窓（grant window）はメインだけが設定する。** 窓の外はバスエラー。許可対象は Main RAM/VRAM/PCMRAM、MMIO `0x80000000..0x8005FFFF`、拡張カード窓。BMC、サブ CPU 自身の制御、BIOS ROM、CPU 予約領域は常に不可（サブ CPU が自分の権限や調停を書き換えるのを防ぐ）。
- **完了時間の保証:** [BMC §1.2](../doc/spec_BMC_DMAC.md) のエイジング（grant 256 回ごとに一段上昇）から、P2 のサブ CPU 要求は他マスターの約 512 回の grant 後に P0 と競る。約 0.1 ms が上限の目安。**この上限は BMC の実装で未検証。**
- **L1 の整合:** サブ CPU の書き込みは DMAC と同じ index 無効化の経路へ。メインの L1 D-cache は write-through なので、メイン→サブの向きは追加処理が要らない。
- **IRQC の source 13** をサブ CPU→メインの通知に割り当てた（5–12 は拡張カード slot 0–7）。
- **BMC の変更:** `PENDING` bit 8、`MASTER_PRIORITY[8]` は `0x0A0`（`0x040` が `MAX_BURST` なので配列の続きには置けない）、`FEATURES`（`0x08C`）で有無を検出。

## 落とし穴

- **SGU は現状、ホストの 1 フレームごとにレジスタを反映する**（`src/devices/sgu/sgu.rs`、`is_timing_insensitive`）。サブ CPU がサンプル精度で制御しても、エミュレータでは 1 フレーム単位でしか効かない。ミリ秒の目標には影響しないが、「メインがビジーでも音が乱れない」ことをエミュレータで確かめるには、SGU 書き込みのタイムスタンプが要る（仕様 §10 の 4）。
- 現行のエミュレータは、DMAC・SGU・VRAM と CPU の SDRAM 競合による遅れを再現しない（`doc/spec_SDRAM_timing.md` §5）。サブ CPU も同じ精度でよい。
- サブ CPU の書き込みで `bus_error` を立てる経路は、`BusAccessSource::Cpu` 専用（`src/bus.rs` の `latch_bus_error`）。実装では、サブ CPU 用の別の source を足し、バスエラーをサブ CPU だけへ返す。
- DMAC を許可窓に入れると、サブ CPU は任意の RAM への DMA を起こせる。窓の中身はメインの責任。
- 周辺機器（SGU のチャンネルなど）の所有者はソフトウェアで決める。ハードウェアの所有切り替えは置かなかった。

## 未決事項

`doc/spec_SubCPU.md` §10（SRAM 大きさ、窓の数と粒度、サイクル表、SGU のタイムスタンプ）。

## 検証

文書のみの変更。実装はまだない。
