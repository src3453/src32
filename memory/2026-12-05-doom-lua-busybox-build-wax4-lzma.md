# DOOM／Lua／BusyBox の再ビルドと WAX v4 LZMA のサイズ

- 外部ソースは `target/` の `doom-work/doomgeneric`（`e257a095…`）、`lua-work/lua-5.5.1`、`busybox-work/busybox-1.36.1`、`newlib-work/newlib-4.4.0.20231231`。Clang は `C:/Program Files/LLVM/bin/clang.exe`（20.1.8）、llvmlite は LLVM 22。
- BusyBox は WSL Ubuntu で `tools/pkcl/busybox.py --stage configure`（gcc と make だけで通り、bison と WSL の Clang は不要だった）、コンパイルとリンクは Windows で行える。その際は (1) `bb/host-build.log` の `/mnt/c/` を `C:/` に置換、(2) `ar` を `llvm-ar.exe` に差し替え、(3) `target_sources` のキーを `/` 区切りに揃える。(3) を忘れると `compiled 1 of 1` になり `@main` 未定義でリンクに失敗する。
- WSL の既定シェルは fish なので、`wsl.exe -d Ubuntu -e bash script.sh` のようにスクリプトで渡す。
- ビルドスクリプト 3 本は `--compress` を driver に渡さないので、成果物は非圧縮。次は同じ WAX の TEXT／DATA を `wax4.lzma_compress`（辞書 64 KiB）で詰め直した実測（byte）。

| 対象 | 非圧縮 | LZMA | 比 |
| --- | ---: | ---: | ---: |
| doom.wax | 1,219,792 | 254,760 | 20.9% |
| lua.wax | 1,344,432 | 251,548 | 18.7% |
| busybox.wax（標準） | 618,096 | 134,276 | 21.7% |
| busybox.wax（ash） | 794,840 | 175,340 | 22.1% |

- LZMA 版の doom（`-warp 1 1 -fnd-frames 4`、終了コード 0）、lua（`print`）、busybox ash（`echo`、パイプ）は testbench（cached-relaxed、RAM 64 MiB、BIOS 起動）で動作した。標準構成の busybox は起動していない。展開にかかる起動時間は測っていない。
