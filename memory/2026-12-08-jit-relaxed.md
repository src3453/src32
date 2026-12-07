# jit-relaxed: U モードも native で動かす緩い JIT

詳細と計測は `doc/cpu-jit-design.md` の「jit-relaxed（2026-12-08）」、契約は `doc/spec_CPU.md` の「Experimental relaxed JIT」。

- 契約: IRQ のサンプリングと受理はブロック境界だけ（最大 1 ブロック遅れる）。ブロックのキーは（仮想 PC, 物理 PC）で、物理 4 KiB ページをまたがず、そのページの RAM 世代だけで有効性を判定する（Cached の decode cache に依存しない）。U モードのフェッチ／データは `SystemState::translate_without_walk`（領域か TLB ヒットだけ、walk しない）で変換し、ミス・フォールト・ページ跨ぎ・タイミング依存デバイスはブロックを止めてインタプリタに任せる。ブロックは実行予算と待機デバイス区間に収めるので、タイマー期限と予算終端の扱いは cached-relaxed と同じ。
- 速度の落とし穴（どれも Foundation の起動を cached-relaxed より遅くしていた）:
  - インタプリタが 1 命令進むたびに `run_jit` が呼ばれる。ブロックがない場合の経路で preview を作る、レジスタブロックを同期する、IRQ を読む、といった処理をすると、インタプリタと同程度のコストになる。今は直接マップの訪問表 1 回で返し、ブロックが見つかってから同期する。
  - 訪問回数を減衰させないと、セッション全体で 128 回通っただけのコードまでコンパイルされる（Cranelift は 1 ブロック約 150〜200 µs）。2^18 回ごとに半分にする。
  - Foundation はホットなブロック開始点が多い（プロセスごとの写像や、インタプリタが実行した命令の直後）。上限 1024 では module のリセットと再コンパイルを繰り返したため、relaxed は 8192 にした。
  - Cranelift の `log::info!` がコンパイルした関数の IR を毎回整形していた。`init_logging` の既定フィルタで `cranelift_*=warn` にしている（`RUST_LOG` を指定すれば出る）。
- 計測: `foundation/tests/perf/bench_emu.c`（README の手順。`--frames 300` と `120` の差）。checksum `BENCH_EMU 9974D800` が cached-relaxed と一致すること（`--frames 1200`）。testbench は `CPU cycles: running=… spin_skipped=…` も出す（CPU 方式間で実行サイクルが同じかを確かめる）。
- 既存の失敗（変更と無関係）: `--features jit` の `cpu_jit::fallback_memory_arithmetic_short_mode_and_halt_preserve_cycles`（831/319）。
- 検証: `cargo test --release --features jit --test cpu_jit_relaxed --test cpu_vm --test cpu_privilege`（VM／特権テストの KINDS に JitRelaxed を加え、hot=2 で native を通す）、CPU 系の他の統合テスト、`FOUNDATION_TEST_CPU=jit-relaxed` でシェルテスト（VM と `FND_MM=nommu`）。
- 次の段階: load/store の native 高速パス（ページ LUT）、ブロック連結、Short モード。Cranelift のコンパイル時間が大きいので、独自エミッタとの比較も候補。
