# rvemu: Foundation 上の RISC-V エミュレータ

外部の [riscv_em](https://github.com/franzflasch/riscv_em)（**GPL-3.0**）を pkcl と Newlib で組み、Foundation の `rvemu` コマンド（RV32IMA、Sv32、S/U モード）にします。riscv_em のソースはこのリポジトリに含めません。パッチも当てません。生成した `rvemu.wax` は riscv_em を含むため、配布する場合は GPL-3.0 に従ってください。

## ビルド

確認した upstream は `1bd8564b85027aa34da36914711e4cb5cb114a6c`。Clang（llvmlite と同じメジャー版）と外部の Newlib（[案内](../../examples/newlib-c/README.md)）が必要です。

```powershell
git clone https://github.com/franzflasch/riscv_em.git target/riscv_em
python foundation/boot/build.py target/foundation-boot
python tools/riscvem/build.py --riscv-em-source target/riscv_em --newlib-source target/newlib-work/newlib-4.4.0.20231231 --fnd-wal target/foundation-boot/root/lib/fnd.1.wal --out target/foundation-rvemu
```

`rvemu.wax` をディスクの `/bin/rvemu.wax` に置きます。

## Buildroot Linux

`linux/` は Buildroot 2026.08.2 用の設定です（Linux 6.18.63、OpenSBI 1.8、BusyBox、musl、RV32IMA、Sv32、initramfs）。Linux か WSL で実行します。Buildroot の取得元は <https://buildroot.org/downloads/>（`.sign` の SHA-256 を照合）。ビルド中にツールチェーンやカーネルなど数百 MB をダウンロードし、ディスクを約 10 GB、4 コアで 1 時間前後使います。`cpio` などの Buildroot の必須ツールが必要です。

```sh
bash tools/riscvem/linux/build.sh ~/buildroot-2026.08.2 ~/rvemu-br/out target/riscvem-linux
```

`fw_payload.bin`（OpenSBI + kernel + rootfs、約 9 MiB）と `rvemu.dtb` ができます。出力先 `~/rvemu-br/out` は Linux のファイルシステム上に置きます。生成物は Git に含めません（GPL などのコードを含みます）。

kernel の設定を変えたら、出力先の `rvemu/kernel.config` を消してから実行します。

## Foundation で起動する

`rvemu.wax`、`fw_payload.bin`、`rvemu.dtb` を FS2 ディスクに置き（`foundation/boot/build.py` の `--root DIR` と `--disk-blocks 131072`）、エミュレータの `memory.ram_mib` を 128 にします。

```text
rvemu -d /rvemu.dtb /fw_payload.bin
```

`rvemu login:` が出たら `root`（パスワードなし）で入ります。それより前に打った文字は捨てられます。`src32_testbench` で、root ログインと `uname -a`（`Linux rvemu 6.18.63 … riscv32`）まで確認しています。

### 速度

**非常に遅いです。** `src32_testbench`（`--cpu cached-relaxed`）では、`rvemu login:` が出るまで CPT32 の時間（48 MHz、800,000 cycle/frame）で約 50 分かかりました。MMU を使わない小さなプログラムの実測は RISC-V の約 35,000 命令/秒（RISC-V の 1 命令に SRC32 約 1,200 命令）です。login までの命令数は PC 向けに組んだ移植層で約 6,000 万で、Linux はこれより遅く進みます。時間の大半は上流の命令デコードと、命令ごとの CSR 更新・バスアクセスです。起動時間を減らすため、イメージは起動に不要なサービスを外しています（`linux/post-build.sh`）。

## 使い方

```text
rvemu [-m MiB] [-d DTB] [-n 命令数] [-s] IMAGE
```

- `IMAGE`: ゲスト RAM の先頭 `0x80000000` に置くフラットバイナリ（OpenSBI の `fw_payload.bin` など）。
- `-m`: ゲスト RAM（既定 64 MiB、最大 240）。エミュレータの `memory.ram_mib` はこれに Foundation の分を足した大きさが必要です。
- `-d`: DTB。ゲスト RAM の末尾 64 KiB に置き、`a1` で渡します。
- `-n`: 指定した命令数で終了。`-s`: 終了時に命令数と経過 tick を表示。
- Ctrl+C はシェルがプログラムの終了に使います。ゲストへは `Ctrl+]` `c` で送ります。`Ctrl+]` `q` で終了します。

## 仮想マシン

| アドレス | 内容 |
|---|---|
| `0x00001000` | リセットベクタ（`a0`=hartid、`a1`=DTB） |
| `0x02000000` | CLINT |
| `0x0C000000` | PLIC |
| `0x10000000` | 16550A UART（IRQ 10） |
| `0x80000000` | RAM |

- `mtime` と `time` CSR は実時間ではなく**実行した命令数**です。WFI 中は次のタイマー割り込みへ向けて時間を飛ばします（遠いときは 1 tick ごとに 10 ms 分）。
- タイマー・UART・PLIC は 64 命令ごとに更新します。保留中の割り込みがある間と同期例外は、毎命令処理します。
- メモリ上の DTB（`linux/rvemu.dts`）の RAM は 64 MiB です。`-m` を変えるときは DTB も合わせます。
- PMP は強制しません。

## 移植の注意

SRC32 は big-endian、RISC-V は little-endian です。上流は値をホストの整数として読み書きするため、ゲスト RAM は 4 byte ごとに反転して持ちます。次の上流のモジュールは使わず、`rvemu_foundation.c` の実装に置き換えています。

- `pmp.c`、`clint.c`: little-endian の byte 配列を前提にする。
- `uart_8250.c`: 読み出しで 4 byte を書く（バッファオーバーフロー。big-endian では常に 0 に読める）。送信割り込みが再開せず、tty の出力が止まる。LSR などへの書込みで停止する。
