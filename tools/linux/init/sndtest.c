/* Plays a tone on the SGU card through the raw ALSA ioctls. Usage: sndtest RATE CHANNELS SECONDS */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

static void mask_set(struct snd_pcm_hw_params *p, int var, unsigned bit) {
	struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
	memset(m, 0, sizeof *m);
	m->bits[bit >> 5] |= 1u << (bit & 31);
}
static void iv_set(struct snd_pcm_hw_params *p, int var, unsigned lo, unsigned hi) {
	struct snd_interval *i = &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
	i->min = lo; i->max = hi; i->openmin = i->openmax = 0; i->integer = 0; i->empty = 0;
}

int main(int argc, char **argv) {
	unsigned rate = argc > 1 ? atoi(argv[1]) : 48000, ch = argc > 2 ? atoi(argv[2]) : 2;
	unsigned secs = argc > 3 ? atoi(argv[3]) : 1;
	int fd = open("/dev/snd/pcmC0D0p", O_RDWR);
	if (fd < 0) { perror("open"); return 1; }
	struct snd_pcm_hw_params hw;
	memset(&hw, 0xff, sizeof hw);
	for (int i = 0; i < 3; i++) memset(&hw.masks[i], 0xff, sizeof hw.masks[i]);
	for (int i = 0; i < 12; i++) { hw.intervals[i].min = 0; hw.intervals[i].max = ~0u; hw.intervals[i].openmin = hw.intervals[i].openmax = hw.intervals[i].integer = hw.intervals[i].empty = 0; }
	hw.rmask = ~0u; hw.cmask = 0; hw.info = ~0u; hw.msbits = 0; hw.rate_num = 0; hw.rate_den = 0; hw.fifo_size = 0;
	memset(hw.reserved, 0, sizeof hw.reserved);
	hw.flags = 0;
	mask_set(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	mask_set(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_BE);
	mask_set(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, 0);
	iv_set(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, ch, ch);
	iv_set(&hw, SNDRV_PCM_HW_PARAM_RATE, rate, rate);
	iv_set(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 512, 512);
	iv_set(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4, 4);
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) { perror("HW_PARAMS"); return 1; }
	struct snd_pcm_sw_params sw;
	memset(&sw, 0, sizeof sw);
	sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
	sw.period_step = 1; sw.avail_min = 512;
	sw.start_threshold = 1024; sw.stop_threshold = 2048 * 4; sw.boundary = 2048 * 4 * 1024;
	if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) { perror("SW_PARAMS"); return 1; }
	if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) { perror("PREPARE"); return 1; }
	/* square wave: 100 Hz on the left (+8000), 200 Hz on the right (-8000..+8000 half scale) */
	unsigned total = rate * secs, done = 0;
	static unsigned char buf[512 * 4];
	while (done < total) {
		unsigned n = total - done > 512 ? 512 : total - done;
		for (unsigned i = 0; i < n; i++) {
			unsigned t = done + i;
			int l = ((t * 100 / rate) & 1) ? -8000 : 8000;
			int r = ((t * 200 / rate) & 1) ? -4000 : 4000;
			for (unsigned c = 0; c < ch; c++) {
				int v = c ? r : l;
				buf[(i * ch + c) * 2] = (v >> 8) & 255;
				buf[(i * ch + c) * 2 + 1] = v & 255;
			}
		}
		struct snd_xferi x = { .result = 0, .buf = buf, .frames = n };
		if (ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) { perror("WRITEI"); return 1; }
		done += n;
	}
	if (ioctl(fd, SNDRV_PCM_IOCTL_DRAIN) < 0) perror("DRAIN");
	puts("played");
	return 0;
}