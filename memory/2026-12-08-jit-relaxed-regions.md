# jit-relaxed: ページ内の領域コンパイル（第 4 段階）

詳細と計測は `doc/cpu-jit-design.md` の「jit-relaxed の領域コンパイル（2026-12-08）」、契約は `doc/spec_CPU.md` の「Experimental relaxed JIT」。前段は `2026-12-08-jit-relaxed*.md` の 3 件。

- 先に測る: 遷移（ブロック → 次の PC）の回数を数えたら、ホットなループは 3〜8 ブロックでできていて、自分自身へ戻るブロックはほとんどなかった。自己ループだけを native で回す案は効果がなかった。最適化の前に、実際の遷移を一時的なカウンタで数えること。
- 待機区間は 255 サイクル以下（`RELAXED_DEVICE_WINDOW`）なので、1 回の native 実行もそれを超えない。領域を大きくしても、Rust に戻る回数はこれより減らない。
- JAL の呼び先をたどると、呼び先が呼び出し元ごとの領域に複製され、コンパイル時間が 3 倍以上になった。戻り先を入口にするほうがよい。上限は 32 命令が最良だった（Cranelift の `opt_level` は既に none で、時間は IR の量に比例する）。
- 入口は leader ごとに登録する。登録しないと、区間の終わりでループの途中から再開するたびに新しい領域ができる。
- Cranelift の落とし穴: `JumpTableData::new(default, &table)` の default に table の要素と同じ `BlockCall` を使うと、SSA ビルダが変数の引数を同じ value list に 2 回足し、release では `remove_constant_phis` の範囲外アクセスで panic する（debug では verifier も通らない）。default 用に別の `block_call` を作る。`icmp` の結果はすでに i8 なので `uextend.i8` は verifier エラーになる。
- 生成コードの不具合は release では verifier が無効で見えにくい。まず `cargo test --features jit`（debug、verifier 有効）で回す。コンパイル失敗は `compile_failures` に数えられ、テストは native 命令数の検査で失敗する。
- 出口の契約: 1 命令も実行せずに出たときだけ、`budget_stop` を見て Rust 側でデバイスを flush する。それ以外（TLB ミスで止まったなど）で flush すると、cached-relaxed とデバイスの進み方が変わる。
- 検証: `cargo test --release --features jit --test cpu_jit_relaxed --test cpu_vm --test cpu_privilege`（`multi_block_loops_run_as_one_region` を追加）、同じテストを debug でも、CPU 系の他の統合テスト（`cpu_jit` の fallback テスト 1 件は既存の失敗）、`FOUNDATION_TEST_CPU=jit-relaxed` でシェルテスト（VM と `FND_MM=nommu`）。`--frames 1200` の `BENCH_EMU 9974D800` と `CPU cycles` が cached-relaxed と一致すること。
- DMA／IDC 転送中は `native_idle_budget` が 0 で、インタプリタだけが進む。このとき native 関数を呼んで「0 命令」を返させると、インタプリタの 1 命令ごとに無駄な呼び出しが入る。`cycle_limit == 0` なら呼ばずに抜ける（flush できるときだけ flush）。DMA／IDC 中の jit-relaxed は、ディスク起動の通しテストではまだ確かめていない（`foundation/tests/disk` は `FOUNDATION_TEST_CPU` を見ない）。
