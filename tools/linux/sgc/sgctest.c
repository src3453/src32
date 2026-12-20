/* Exercises /dev/sgc (raw ioctls and mmap) and libsgc on it: a drawing whose pixels
 * check_picture.py verifies from --dump-framebuffer. Usage: sgctest [HOLD_SECONDS]
 * (output lines start with SGCTEST). */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <foundation/libsgc.h>
#include <linux/cpt32_sgc.h>

#define T(...) do { printf("SGCTEST " __VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static int fails;
#define CHECK(c, what) do { if (c) T("ok %s", what); else { T("FAIL %s (errno %d)", what, errno); fails++; } } while (0)

static void raw_tests(void) {
	int fd = open("/dev/sgc", O_RDWR);
	CHECK(fd >= 0, "open /dev/sgc");
	if (fd < 0) return;
	int second = open("/dev/sgc", O_RDWR);
	CHECK(second < 0 && errno == EBUSY, "second open is EBUSY");
	struct sgc_status st = {0};
	CHECK(ioctl(fd, SGC_IOC_STATUS, &st) == 0 && st.id == 0x53474331u, "status id SGC1");
	T("fifo free %u output gp %u", st.fifo_free, st.output_gp);

	uint8_t *pool = mmap(0, SGC_POOL_END - SGC_POOL_START, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(pool != MAP_FAILED, "mmap window pool");
	if (pool != MAP_FAILED) {
		for (int i = 0; i < 4096; i++) pool[i] = (uint8_t)(i * 7);
		uint8_t buf[256];
		for (int i = 0; i < 256; i++) buf[i] = (uint8_t)(255 - i);
		struct sgc_data d = {SGC_POOL_START + 0x10000, sizeof buf, (uintptr_t)buf};
		CHECK(ioctl(fd, SGC_IOC_POOL_WRITE, &d) == 0, "POOL_WRITE");
		int bad = 0;
		for (int i = 0; i < 4096; i++) bad += pool[i] != (uint8_t)(i * 7);
		for (int i = 0; i < 256; i++) bad += pool[0x10000 + i] != buf[i];
		CHECK(!bad, "pool reads back through mmap");
		munmap(pool, SGC_POOL_END - SGC_POOL_START);
	}
	struct sgc_data out = {SGC_POOL_START - 4, 4, (uintptr_t)"abcd"};
	CHECK(ioctl(fd, SGC_IOC_POOL_WRITE, &out) < 0 && errno == EINVAL, "POOL_WRITE below the pool refused");
	out.offset = SGC_POOL_END - 2;
	CHECK(ioctl(fd, SGC_IOC_POOL_WRITE, &out) < 0 && errno == EINVAL, "POOL_WRITE past the pool refused");
	uint32_t odd = 0;
	CHECK(write(fd, &odd, 3) < 0 && errno == EINVAL, "write length not a multiple of 4");
	struct sgc_target t = {SGC_POOL_START, 16, 16, 0};
	CHECK(ioctl(fd, SGC_IOC_SET_TARGET, &t) < 0 && errno == EINVAL, "SET_TARGET needs INDEX8");
	close(fd);
}

int main(int argc, char **argv) {
	raw_tests();

	static uint32_t buf[512];
	cpt_sgc g;
	CHECK(cpt_sgc_open(&g, buf, 512) == FND_OK, "libsgc open");
	/* CLUT: 0 dark blue, 1 red, 2 green, 3 blue, 4 yellow, 5 magenta, 6 white */
	static const uint8_t clut[7 * 3] = {0, 0, 64, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0, 255, 0, 255, 255, 255, 255};
	CHECK(cpt_sgc_display_init(&g, 0, 7, clut) == FND_OK, "CLUT through display_init");

	uint32_t pattern_bytes = 0;
	CHECK(fnd_sgc_sprite_init(g.dev, 1, &pattern_bytes) == FND_OK && pattern_bytes == SGC_PATTERN_BYTES, "sprite init");
	uint8_t pattern[32];
	memset(pattern, 0x55, sizeof pattern);	/* 8x8, every texel index 5 */
	CHECK(fnd_sgc_pattern_write(g.dev, 0, pattern, sizeof pattern) == FND_OK, "pattern write");
	uint8_t sat[16] = {0, 200, 0, 150, 8, 8, 0, 0, 0, 0, 0, 0, 2, 2, 1, 0};	/* x 200, y 150, 8x8, scale 2 */
	CHECK(fnd_sgc_sat_write(g.dev, 0, sat, 1) == FND_OK, "SAT write");
	sat[4] = 0;
	CHECK(fnd_sgc_sat_write(g.dev, 0, sat, 1) == FND_E_BAD_ARG, "SAT entry of width 0 refused");
	sat[4] = 8;

	/* no SCREEN_FILL: FIFO drawing is above the sprites and would hide the one at (200, 150) */
	CHECK(cpt_sgc_rect(&g, 20, 20, 60, 40, 1) == FND_OK, "rect");
	CHECK(cpt_sgc_line(&g, 0, 239, 319, 239, 2) == FND_OK, "line");
	CHECK(cpt_sgc_triangle(&g, 120, 100, 180, 100, 150, 60, 4) == FND_OK, "triangle");
	CHECK(cpt_sgc_fill_ellipse(&g, 60, 150, 30, 20, 3) == FND_OK, "filled ellipse");
	CHECK(cpt_sgc_glyph(&g, 'A', 240, 40, 6) == FND_OK, "glyph");
	CHECK(cpt_sgc_flush_wait(&g) == FND_OK, "flush");

	fnd_sgc_status st;
	CHECK(cpt_sgc_status(&g, 0x1E, &st) == FND_OK, "status");
	T("status %#x fifo used %u", st.status, st.fifo_used);
	CHECK(!(st.status & (SGC_STATUS_INVALID_CONFIG | SGC_STATUS_INVALID_SPRITE | SGC_STATUS_FIFO_ERROR)), "no device error");

	T("%s", fails ? "FAILED" : "PASSED");
	int hold = argc > 1 ? atoi(argv[1]) : 0;
	if (hold) sleep(hold);
	cpt_sgc_close(&g);
	return fails != 0;
}
