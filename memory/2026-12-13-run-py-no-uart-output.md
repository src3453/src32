# run.py --no-uart-output（ホスト側でUART出力を捨てる）

- `foundation/run.py --no-uart-output` はエミュレータ（`cpt32`）の同名オプションを渡し、UART の stdout へのエコーだけを止めます。ゲスト（console の UART 複製）は変えないので、送信にかかるゲスト時間は同じです。stdin からの UART 入力、tracing のログ、`--uart-tcp` の線には影響しません。
- `foundation/tests/launcher` はこの作業の前から 2 件失敗します（`keymap` が `launcher.DESCRIPTIONS` にない、など）。
