# Foundation Uxn / Varvara インタプリタ

## 契約

- `foundation/bin/uxn_core.h` は WAX とホストテストの両方が include する CPU 本体。
  Foundation の IPC を知らず、DEI/DEO は `dei`/`deo` コールバック（未設定なら
  device page の直接読み書き）に逃がす。
- opcode の mode は `0x20` short、`0x40` return、`0x80` keep。`0x00` 系は
  BRK/JCI/JMI/JSI/LIT/LIT2/LITr/LIT2r の 8 個だけで、これは `ins & 0x1f == 0`
  として先に分岐する。LIT は keep が常に有効。
- オペランドは「pop する前に読む」。keep のときは pop しない。stack pointer は
  `uint8_t` で、0 から 1 引くと 0xff になる。読み出しも `(uint8_t)(ptr - offset)`
  で wrap させる。テスト `test_devices_and_wrap` がこれを固定している。
- サイズが mode で変わる値と、常に byte/short の値を混同しない。
  例: `SFT` のシフト量は常に byte、`LDA`/`STA` のアドレスは常に short、
  `JCN` の条件は常に byte、`STZ`/`STR`/`DEO` のアドレスは byte。
- `JSR` は戻り先を「反対側」の stack に short で積む。`STH` も反対側へ移す。
  `JCI` は常に working stack から条件を 1 byte pop する。
- Uxn のメモリは 16-bit で wrap する。スプライトの 2bpp 読み出しも
  `uint16_t` の index で wrap させる（bank 0 の配列外へ出さない）。

## Foundation 側の落とし穴

- **SGC への最後の flush**。`libsgc` の描画呼び出しは caller のバッファに積むだけで、
  `cpt_sgc_flush` を呼ぶまで FIFO へ行かない。差分描画が終わって
  `screen_dirty = 0` にすると、次フレームの「dirty なら flush」に入らず、
  最後の RECT がバッファに残ったまま画面に出ない。`render_some` の終端で
  `cpt_sgc_flush` を返すこと。
- **SGC は遅延オープン**。console だけの ROM が `/dev/sgc` と `/dev/fb0` を開くと
  PCG の文字がビットマップに隠れ、Hello World の出力が見えなくなる。
  Screen の vector/pixel/sprite で初めて `screen_ensure()` する。
- `cpt_sgc_close` は SGC をリセットして描画を消す。終了時のコンソール出力は
  SGC を閉じた後に flush する（`cleanup` の順序）。
- Screen の 2 layer は SGC の 1 plane に合成する。背景は layer 値 0..3、
  前景は 4/8/12（`layer_mask` と `blend_lut` の組み合わせ）。CLUT は
  `System/r,g,b` の 4bit×4色から 0..3 だけ書く。
- `Screen/width`/`height` の読み出しは常に実サイズ 320/240 を返す。
  DEO で上書きされた dev byte を DEI で戻し、DEO 時も実サイズに戻す。
- File の `stat` は `length` 桁を書き、`success` はその桁数。`read`/`write` は
  同じ stream を継続する。`name` を書くと以前の stream を閉じる。
- 音声は 4ch を 44100 Hz stereo に混合して SGU の FIFO に空きがある分だけ入れる。
  音声を一切使わない ROM では `/dev/sgu` を開かない。

## 検証

```powershell
python -m unittest foundation.tests.uxn.test_core -v
cargo build --release --bin src32_testbench
python -m unittest foundation.tests.uxn.test_guest -v
$env:FND_MM='nommu'; python -m unittest foundation.tests.uxn.test_guest -v
```

- `test_core.py` は `uxn_core.h` を共有ライブラリにして ctypes で呼ぶ。
- `test_guest.py` は `test_shell.ShellTests.setUpClass` で全コマンド入りの
  イメージを作り、`fs2.Volume` で ROM を足す。`--type` の改行は
  Python 文字列で `\\n`（実際の改行ではなく backslash-n）にする。
- `--expect-pixel` は SGC が動き続けている必要がある。プログラムが
  `System/state` で終了すると `cpt_sgc_close` が描画を消すため、
  画素テストの ROM は終了しない。
- ビルドを絞るときは `--commands uxn --libs sgc`。`uxn` は libsgc を import する。

## 既知の未実装

Mouse イベント、Console の子プロセス実行（0x1c〜0x1f）、Screen の実サイズ変更、
System/metadata、debug screenshot。いずれも `doc/spec_Foundation_uxn.md` に明記。
