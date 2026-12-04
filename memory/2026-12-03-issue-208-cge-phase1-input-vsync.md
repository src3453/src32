# CGE フェーズ 1: `/dev/input` と `FB_WAIT_VSYNC`（Issue #208 の続き）

- 実装: `foundation/kernel/input.c`（新規）、`fb.c`（VSync カウンター、`FND_FB_WAIT_VSYNC`）、`ipc.c`（kind 16 = `/dev/input`、18 = `dev.coninput`、WAIT の停車）、`services/console/con_pcg.c`（FIFO を直接読まず `dev.coninput` を読む）。API の正は `doc/spec_Foundation_API.md` §9.8 と §9.1。テストは `foundation/tests/input`（`FND_MM=nommu` でも）。
- **FIFO はカーネルだけが読む**。tick（100 Hz）とデバイス呼び出しのたびに drain する。IRQC source 3 は使わない（FIFO 256 件に対し tick は 10 ms で足りる）。console か `/dev/input` が開いているときだけ読む。Tang（`FND_PLATFORM_TANG`）は FIFO がないので NO_MEDIA。
- **console への受け渡しは生イベント**（`dev.coninput`、`FND_CAP_SVC` を持つプロセスだけ）。decode と修飾キーの追跡は従来どおり console の中。GRAB 中は console へ渡さないが、(1) console が押下を見たキーの解放、(2) Ctrl+C（押されている Ctrl を先に渡す）だけは渡す。これを怠ると console の `held` が固着する。
- **VSync カウンターは `/dev/fb0` か `/dev/input` が開いている間だけ数える**。最初は IRQ0 を起動時から有効にしたが、`foundation/tests/irq` が「IRQ0 は未束縛なら無効、解放後も無効」を契約として確かめている（サービスが IRQ0 を `IRQ_BIND` できる）ので、参照数（`fb_vsync_acquire`／`release`）で有効・無効を切り替える形にした。束縛中はサービス優先でカウンターは止まる。
- `FB_WAIT_VSYNC` は `B_PEC_READ` の停車を再利用（`WOULD_BLOCK` を返すと停車し、`ipc_pec_poll` が再試行）。tick の 10 ms 刻みだと粗いので、`fb_vsync_irq` の中でも `ipc_pec_poll` を呼ぶ。時間切れは呼び出し自体が `FND_E_TIMEOUT`（応答メッセージではなく ipc_call の結果）。
- **カーネルの `.c` 一覧を持つテストが複数ある**（`panic`、`code`、`crypt`、`lzma`、`rle`、`tools/llvm-src32/test_toolchain.py`、`boot/build.py`、`CMakeLists.txt`）。ソースを足したら全部に足す。`pec`／`console` のホストテストは別のスタブが要る（`input_*`、`fb_vsync_refresh`、`cpt32_syscall`）。
- testbench に `--pad FRAME:SLOT:connect|disconnect|button:N:0|1|axis:N:V|trigger:N:V` と `--mouse FRAME:button:N:0|1|pos:X:Y|rel:DX:DY|wheel:V:H` を足した。
- テストの罠: ゲストの起動に使ったシェルの Enter の**解放イベント**が open 後に届くので、イベント列の先頭は期待したキーとは限らない（全件を読んで探す）。ゲストが早く落ちるとテスト用に注入したキーがシェルへ漏れて `axecho: command not found` のように見える → 途中に `echo early=$?` を入れて終了コード（`__LINE__`）を見る。GRAB が効いている証拠は、後で打つ `echo` が `xecho` にならないこと。
- `fnd_input_grab(h, on)` は `on` を 0/1 に丸めるので、不正値のテストは `fnd_call` を直接使う。
