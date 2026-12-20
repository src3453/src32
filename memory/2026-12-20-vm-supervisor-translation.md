# 拡張 V: S モードの変換（`VCTL.SEN`）

ネイティブ Linux（MMU 構成）のために `VCTL` bit 1 を足した。仕様は `doc/spec_CPU_vm.md` §4.1。既定は 0 で、Foundation（`EN` だけ）は変わらない。

- **`0xFFFF0000` 以上は S では常に直通**。ベクタのスロット、IRQC、CPU 状態にページ表は要らない。判定は `SystemState::translates(va)`。モードだけを見る `translating()` と使い分ける。
- S は `U = 1` のページを読み書きできるが、実行はできない。`W` は S にも効く（COW のページへの `copy_to_user` がフォルトする）。
- relaxed JIT の S 側の表（`fast[0]`、`dispatch[0]`）は、以前は捨てる必要がなかった。今は `fast_epoch` をモードごとに持つ。変換しない S は `UNTRANSLATED_EPOCH`。
- 以前は **すべての `MTSR`** が `epoch` を進めていた。S 変換でそのままにすると、`STATUS` を書くたび（割り込み禁止のたび）に JIT の表が消える。進めるのは `VCTL`、`PTBR`、リージョンと TLB 操作だけにした。
- TLB は 16 entry のまま。カーネルも 4 KiB ページで引くと足りない見込みなので、level-1 の 4 MiB リーフが次の候補。
- RTL（Tang）には `SEN` がない。`VCTL` に書いて読み戻すと分かる。

検証: `cargo test --features jit --test cpu_vm`（S モードのテスト 6 件を全 CPU 種別で実行）ほか `cpu*` の統合テスト。lib の `cow` 1 件は以前からの失敗。
