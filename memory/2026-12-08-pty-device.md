---
name: pty-device
description: /dev/ptmx と /dev/pty0-7 を担う pty サービス（コンソール互換のスレーブ）の設計と落とし穴
metadata:
  type: project
---

# pty デバイス（`/dev/ptmx`、`/dev/pty0`〜`/dev/pty7`）

- 契約は `doc/spec_Foundation_API.md` §9.10。実装は `foundation/services/pty/main.c`（FNDBOOT モジュール `pty`、`dev.pty`）、テストは `foundation/tests/pty`（guest.c を shell 経由で実行）。
- fs の `/dev` 表は固定なので、1 つのサービスに複数ノードを結ぶために `vfs_devnode.unit` を足し、`fs_dev_open(service, unit, flags, &h)` が `DEV_OPEN a1` に渡す（0 = ptmx、n + 1 = pty<n>）。ほかのデバイスサービスは a1 を見ないので影響しない。`vfs_devnodes` の初期化子は `-Werror=missing-field-initializers` で全エントリに unit が要る。
- スレーブは console のプロトコルをそのまま話し、型は `FND_TYPE_CONSOLE`（`cat`/`more`/pkcl の端末判定が通る）。マスターの書き込みは `con_uart.c` と同じキー列の復号。**復号器は con_uart.c の複製**（pty ごとに状態を持つ必要があるため）。キー列の規則を変えるときは両方を直す。
- `fnd_proc_exec` の子の CONSOLE 役割は親のコンソールを引き継ぐので、pty の子には `FND_EXEC_CONSOLE_STDIN`（新設、`std_in` を CONSOLE にする）が要る。これを忘れると子の `fnd_con_*` は実コンソールへ出る。
- **落とし穴**: 出力はどの要求でも増える（スレーブの write、LINE のエコー、CON_CLEAR）。待っているマスターの read を起こすため、サービスのメインループが要求のたびに全 pty へ `settle()` する。個別の経路で呼び忘れると、別プロセスのスレーブ出力でマスターが固まる（テストの「late」で見つかった）。
- 出力リングは 8192 bytes（最大の書き込み 4096 の LF を全部倍にしても入る）。スレーブの書き込みは全体が入るまで待つ（pipe と同じ）。サービス自身が出す出力（エコーなど）は、満杯なら捨てる（待てないため）。
- nommu は `fork` が `FND_E_UNSUPPORTED` なので、テストの待ち合わせ経路（fork した子）は nommu では飛ばす。VM と nommu の両方でテストを通した。
- 未対応: スレーブの `CON_GET_CURSOR`/`CON_KEY_STATE`/`CON_SET_DISPLAY`/layout、サイズ変更の通知、termios 相当の設定（ONLCR だけ）、ジョブ制御。GUI の `terminal`（foundation/bin/terminal.c）は pty へ移行済み（子ごとに 1 組、スレーブを stdio と CONSOLE にし、実行中のキーはマスターへ送って行編集とエコーはスレーブに任せる。矢印は ESC [ A-D）。`foundation/tests/desktop` の terminal テストで確認。
- 同じ変更で直したテスト: `foundation/tests/fs/test_fs.py` の `/dev` 一覧は `input` が抜けて既に古かった。`foundation/tests/disk/test_disk_boot.py` のモジュール表に `pty` を足した。
