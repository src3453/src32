# jit-relaxed: TLB の追い出しで JIT の表を捨てない

詳細と計測は `doc/cpu-jit-design.md` の「jit-relaxed の TLB 追い出しと無効化」。前段は `2026-12-08-jit-relaxed*.md`、`2026-12-20-vm-supervisor-translation.md`。

- 症状: Linux のビジー時だけ `jit-relaxed` が `cached-relaxed` より遅い。Foundation のベンチ（`bench_emu`）は TLB をあふれさせないので現れなかった。S も変換するゲストは、別に測ること。
- 原因: TLB の fill のたびに `Vm::epoch` が進み、ソフトウェア TLB と約 200 KB の dispatch 表を消していた（数十命令に 1 回）。native 命令の割合は 96% だったので、`jit_stats` の割合だけでは分からない。表を捨てた回数を一時的なカウンタで数えて確定した。
- 契約: JIT が持つ変換は、アーキテクチャの TLB から追い出されたあとも生きる。`TLBINV` はエントリが TLB に残っていなくても必ず JIT に届くこと（`invalidated_since`）。変換やユーザー権限を変える経路を足すときは `Vm::invalidate` か `change_all` を呼ぶ。
- この結果、`TLBINV` を忘れたゲストは `jit-relaxed` でだけ古い変換を使い続ける。CPU 方式で挙動が違う不具合を見たら、まずゲストの TLB 操作の漏れを疑う。
- Linux の負荷を測る手順: `tools/linux/run.py` の `boot(None, bios=True, disks=[...linux.img], inputs=[(840, "コマンド\n")])` を 900 と 1500 frame で実行し、差を取る（Git 管理外のディスクイメージが必要）。ゲスト内の配置が毎回変わるので、命令数などは実行ごとに少し揺れる。
- 検証: `cargo test --release --features jit --test cpu_vm --test cpu_jit_relaxed --test cpu_privilege`（debug でも）、`FOUNDATION_TEST_CPU=jit-relaxed` のシェルテスト（VM と `FND_MM=nommu`）。
- GUI（`cpt32`）で使うには `--features jit` で作り直す。
- 既存の失敗（修正前の 013b423 でも同じ）: `FOUNDATION_TEST_CPU=jit-relaxed` のシェルテストは `test_exit_restarts_shell` と `test_top_*` 2 件が VM／nommu の両方で失敗する。原因は未調査。
