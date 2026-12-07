# jit-relaxed: dispatch cache（第 3 段階）

詳細と計測は `doc/cpu-jit-design.md` の「jit-relaxed の dispatch cache（2026-12-08）」、契約は `doc/spec_CPU.md` の「Experimental relaxed JIT」。前段は `2026-12-08-jit-relaxed.md`、`2026-12-08-jit-relaxed-fast-memory.md`。

- dispatch cache（`DispatchSlot`、モードごとに 4096 slot、仮想 PC で引く）は、ページ世代へのポインタと世代値でヒットを判定する。仮想 PC で引くので、U 用の表は translation epoch が変わったら U 用ソフトウェア TLB と一緒に捨てる。これを忘れると、写像を変えたあとも古いフレームのブロックが走る（`tests/cpu_vm.rs` の `relaxed_jit_dispatch_follows_code_remapping` が検出する）。
- slot が消えた entry の命令列を指さないことは、「entry は世代が変わったときかリセットでしか消えない」に依存する。entry を別の理由で消す処理（LRU など）を足すなら、dispatch 表も消すこと。
- IRQC 出力と待機区間は、Bus の flush と helper アクセス（`context.deferred != 0`）のあとだけ読み直す。native の RAM アクセスはデバイスを動かさないので、これで毎回読むのと同じ結果になる。native 側でデバイスに触れる経路を足すなら、この前提が崩れる。
- 訪問回数の減衰を「lookup の回数」で数えると、cache ヒットが lookup を通らないので減衰が遅れ、コンパイルが増える。CPU サイクル（`HEAT_DECAY_CYCLES = 1 << 19`）で数える。
- 計測は `bench_emu` のビジー区間で 773 ms → 570〜670 ms（cached-relaxed は約 4.1〜4.4 s）。ホストの揺れが ±15% あるので、比較は交互に複数回測る。`--frames 1200` の `BENCH_EMU 9974D800` と `CPU cycles: running=… spin_skipped=…` が cached-relaxed と一致することを毎回確かめる。
- 検証: `cargo test --release --features jit --test cpu_jit_relaxed --test cpu_vm --test cpu_privilege` と CPU 系の他の統合テスト（`cpu_jit` の fallback テスト 1 件は既存の失敗）、`FOUNDATION_TEST_CPU=jit-relaxed` でシェルテスト 32 件（VM と `FND_MM=nommu`）。
- 次の候補: 自分自身への分岐を native のまま回す、ブロック間の直接ジャンプ、Short モード。
