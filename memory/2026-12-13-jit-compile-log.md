# JIT のコンパイル通知ログ

- `src/cpu_jit.rs` は native コードのコンパイル成功を `tracing::info!` で出す。経路は 3 つ（batch tier、jit-relaxed の region、strict tier）で、コンパイル経路を足すときはログも足す。
- 抑えるには `RUST_LOG=info,cpt32::cpu=warn`。
- testbench で確かめるときは BIOS のある `config.yaml` のない directory から実行する（リポジトリルートでは raw プログラムが実行されず、1 件もコンパイルされない）。
