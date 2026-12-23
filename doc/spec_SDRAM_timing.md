# Main RAM (SDRAM) タイミングモデル

FPGA 版（Tang Console、Winbond W9825G6KH-6、`src32-sv` の `sdram_shared` /
`sdram_ctrl`）の Main RAM のレイテンシとスループットを、エミュレータの
パイプライン CPU で再現します。実装は `src/sdram.rs` です。時間だけのモデルで、
データは常にバスから読みます。

## 1. 設定

`config.yaml`（GUI と `src32_testbench` の両方が読みます）:

```yaml
sdram:
  model: exact      # off | simple | exact（省略時 off）
  clock_mhz: 48     # 1..166（省略時 48）
```

- パイプライン CPU 専用です。ほかの `--cpu` との併用はエラーになります。
- FPGA は CPU と SDRAM が同じクロックなので、`clock_mhz` を省略すると
  `cpu.clock_mhz`（マスタークロック、§1.1）に従います。両方を書いて値が違うとエラーです。
  `cpu.clock_mhz` を書かずに `sdram.clock_mhz` だけを書いた場合は、それがマスタークロックになります。
- モデル有効時は spin loop の早送りを無効にするため、実行は遅くなります。
- `src32_testbench` は終了時に種類ごとの回数・バイト数・停止サイクルを出力します。

### 1.1 マスタークロック（`cpu.clock_mhz`）

```yaml
cpu:
  clock_mhz: 100    # 1..400（省略時 48）。SDRAM モデルの有無に関係なく有効
```

マスタークロックは 1 フレームの CPU サイクル数（`clock / 60`）と、PeC のタイマー
プリスケーラ・RTC のサイクル基準を決めます。ホスト実時間に対するゲストの速さが
変わるだけで、ゲストから見た時間（秒）は保たれます。VDP の分周定数（`VDP_CLOCK` など）は
参照用の定数で、実行時の値には影響しません。ゲストは BMC の `SYSTEM_CLOCK`
（[BMC §1.6](spec_BMC_DMAC.md)）でこの周波数を取得できます。

## 2. モデル

| モデル | 内容 |
|---|---|
| `exact` | 調停器とコントローラの状態機械を 1 クロックずつ進めます。リフレッシュの位相と衝突も再現します |
| `simple` | アクセス種別ごとの固定値に、直前の転送後の 2 クロックと平均リフレッシュ待ちを足します |

## 3. タイミングパラメータ

RTL の既定値を使い、-6 グレードのデータシート（Rev. A04）の ns 値に足りない
クロックではサイクル数を増やします。

| パラメータ | データシート | 48 MHz | 100 MHz |
|---|---|---|---|
| CAS latency | CL2: tCK >= 7.5 ns | 2 | 3（RTL は 66.7 MHz 超で CL3） |
| tRCD / tRP | 15 ns | 1 / 1 | 2 / 2 |
| tRC | 60 ns | 4 | 6 |
| tWR | 2 tCK | 2 | 2 |
| リフレッシュ間隔 | 64 ms / 8192 | 375 | 781 |

## 4. レイテンシとスループット

アイドル状態のコントローラに要求を出してから最後の ack が見えるまでのクロック数
（`N`）と、同じ種類を連続実行したときの帯域（周期 `N + 2`、リフレッシュを除く。
リフレッシュで約 2% 下がります）。

| アクセス | 48 MHz | 帯域 | 100 MHz | 帯域 |
|---|---|---|---|---|
| 32 bit read | 8（167 ns） | 19.2 MB/s | 10（100 ns） | 33.3 MB/s |
| 32 bit write | 6（125 ns） | 24.0 MB/s | 7（70 ns） | 44.4 MB/s |
| 32 byte line fill | 22（458 ns） | 64.0 MB/s | 24（240 ns） | 123 MB/s |

CPU に加える停止サイクル（L1 ヒット 1 サイクルとの差）は、ミス（line fill）が
`N + 3`、ストア（write-through）と非キャッシュの読み出しが `N - 1` です。直前の
転送やリフレッシュを待つ分は、さらに加わります。

## 5. 再現しないもの

- FPGA コア自体のアクセス段（NEXT / CHK / BUS）。エミュレータの実行時間は実機と
  一致しません。再現するのはメモリによる停止だけです。
- DMAC、SGU の PCM 読み出し、VRAM との競合と、それらの窓のアクセス時間。
- アライメントをまたぐアクセスの 2 回目の転送、ページテーブルウォーク。
- 電源投入時の初期化と、SDRAM クロック位相などの電気的な成立性。`exact` の一致は
  サイクル数の話で、そのクロックで実機が動くことは保証しません。

## 6. 検証

```powershell
cargo test --lib sdram
cargo test --test sdram_rtl
```

`tests/fixtures/sdram_rtl_trace.txt` は、実 RTL を Icarus Verilog で動かして
記録した ack サイクルです（25 / 48 / 66 / 100 MHz、各 400 件、単一マスタ）。
`sdram_ctrl.sv` / `sdram_shared.sv` を変えたら作り直します:

```powershell
python tools/sdram/gen_rtl_trace.py <src32-sv のパス>
```
