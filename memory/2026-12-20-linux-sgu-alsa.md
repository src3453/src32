---
name: linux-sgu-alsa
description: SRC32 Linux の SGU FIFO DAC を使う ALSA 再生カードの設計と落とし穴
metadata:
  type: project
---

`sound/drivers/cpt32_sgu.c`（`cpt32,sgu`、reg 0x80020000 の 0x2000、`SND_CPT32_SGU`）。SGU コア 0 の FIFO DAC（WAVEFORM 5、v2.1 以降）で再生する ALSA カード「CPT32 SGU」。`/dev/snd/pcmC0D0p`、S16_BE、1〜2 ch。ch0 を左（PANPOT 0xF0）、ch1 を右（0x0F）にし、モノラルは ch0 だけ PANPOT 0xFF。シンセ側（波形テーブル、PCM RAM、変調）は未対応で、Foundation の `/dev/sgu` 相当は別に作る。

- **レートは 48000 を 1〜6 で割った値だけ**: 48000、24000、16000、12000、9600、8000 Hz（FREQUENCY が間引き数。FREQUENCY = 48000/rate − 1）。44100 は `HW_PARAMS` が EINVAL になる（alsa-lib の plug が変換する前提）。
- **割り込みなし**: FIFO は 2048 サンプルで、4 ms の hrtimer が `appl_ptr` までのフレームを FIFO の空きに入れる。`pointer` は「入れたフレーム − FIFO_COUNT」（DAC が取った分）。ring buffer の中の、まだ書かれていない部分は絶対に入れない（古いデータが鳴る）。
- **FIFO_COUNT は 16 bit を 2 byte で読む**ので、読む間に変わる。高位 byte を 2 回読んで一致するまで繰り返す（Foundation の `sgu.c` と同じ）。
- **PHASE_RESET は読むだけで効く**（FIFO と保持値を空にする）。停止・prepare で読む。`PCM_CONTROL` bit0 が再生。
- **`sync_stop` は int を返す**（6.18 の `snd_pcm_ops`）。
- 出力は 1/4 に減衰され、パンが掛かる（仕様 §4.3 と §6）。±8000 の矩形波を書くと左が ±4000。
- CPU の負荷: 1 フレームで MMIO 書き込みが 2 ch×2 byte。48 kHz ステレオで約 20 万回/秒。
- **検証**: `tools/linux/init/sndtest.c`（生の ioctl で HW_PARAMS/WRITEI/DRAIN。alsa-lib 不要）を musl でビルドして rootfs に足し、`run.py ... -- --dump-audio out.raw`（s16 LE ステレオ 48 kHz の生データ）で解析した。48000/16 bit 2ch で、100 Hz（左）と 200 Hz（右）の矩形波が 48000 フレームちょうど、途切れなし。8000 Hz モノラル 1 秒は 48000 出力フレーム。ビルドは `make headers_install`（ARCH=src32）で出した `/tmp/khdr/include` を `-I` に使う（kernel の uapi を直接 include すると `__attribute_const__` で失敗する）。
- `/dev/snd` のノード（`pcmC0D0p` は 116:16、`controlC0` は 116:0）は devtmpfs が作る。
- **未確認**: mmap、中断・再開、複数回の再生、alsa-lib の plug 経由、長時間のアンダーラン回復、GUI 実機の音。

関連: [[linux-idc-disk]]、[[linux-vdp-fb]]