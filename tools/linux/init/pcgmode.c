/* pcgmode [0|1|2]: the PCG text console's display mode, as Foundation's `mode`.
 *   0  40x30, 8x8     1  80x30, 8x8     2  80x30, 8x16
 * Mode 2 shows double width characters (Japanese etc.) as 16x16 glyphs when the
 * driver finds its font, /lib/firmware/cpt32/unifont-bmp.chr.
 * Without an argument it prints the current mode. `40`, `80` and `8x16` are
 * accepted as well. The mode is the "mode" attribute of the console driver
 * (drivers/video/console/cpt32con.c). */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ATTR "/sys/bus/platform/devices/80000000.display/mode"
static const char *const names[3] = {"40x30, 8x8", "80x30, 8x8", "80x30, 8x16"};

static int usage(void) {
	fputs("usage: pcgmode [0|1|2]   (0 = 40x30, 1 = 80x30, 2 = 80x30 8x16)\n", stderr);
	return 1;
}

int main(int argc, char **argv) {
	if (argc > 2) return usage();
	int mode = -1;
	if (argc == 2) {
		const char *a = argv[1];
		if (!strcmp(a, "0") || !strcmp(a, "40")) mode = 0;
		else if (!strcmp(a, "1") || !strcmp(a, "80")) mode = 1;
		else if (!strcmp(a, "2") || !strcmp(a, "8x16")) mode = 2;
		else return usage();
	}
	int fd = open(ATTR, mode < 0 ? O_RDONLY : O_WRONLY);
	if (fd < 0) { perror("pcgmode: " ATTR); return 1; }
	if (mode >= 0) {
		char c = '0' + mode;
		if (write(fd, &c, 1) != 1) { perror("pcgmode"); return 1; }
		return 0;
	}
	char buf[16];
	int n = read(fd, buf, sizeof buf - 1);
	if (n < 1 || buf[0] < '0' || buf[0] > '2') { fputs("pcgmode: unexpected mode\n", stderr); return 1; }
	puts(names[buf[0] - '0']);
	return 0;
}
