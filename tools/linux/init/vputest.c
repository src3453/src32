/* Exercises /dev/vpu: info, heap mmap, command checks, a v1 triangle on a cleared plane.
 * Usage: vputest [HOLD_SECONDS]   (the output lines start with VPUTEST) */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/cpt32_vpu.h>

#define T(...) do { printf("VPUTEST " __VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

static int fails;
#define CHECK(c, what) do { if (c) T("ok %s", what); else { T("FAIL %s (errno %d)", what, errno); fails++; } } while (0)

static int send(int fd, const uint32_t *w, unsigned n) { return write(fd, w, n * 4); }

int main(int argc, char **argv) {
	int fd = open("/dev/vpu", O_RDWR);
	if (fd < 0) { T("FAIL open (errno %d)", errno); return 1; }
	struct vpu_info info;
	CHECK(ioctl(fd, VPU_IOC_INFO, &info) == 0, "info");
	T("heap %u caps %#x limits %#x fifo %u %ux%u", info.heap_bytes, info.caps, info.limits,
	  info.fifo_words, info.width, info.height);

	int second = open("/dev/vpu", O_RDWR);
	CHECK(second < 0 && errno == EBUSY, "second open is EBUSY");

	/* the client heap: write through mmap, read back */
	volatile uint32_t *heap = mmap(0, info.heap_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(heap != MAP_FAILED, "mmap heap");
	if (heap != MAP_FAILED) {
		int bad = 0;
		for (unsigned i = 0; i < info.heap_bytes / 4; i += 97) heap[i] = i * 2654435761u;
		for (unsigned i = 0; i < info.heap_bytes / 4; i += 97) bad += heap[i] != i * 2654435761u;
		CHECK(!bad, "heap reads back");
	}

	/* refused commands */
	uint32_t set_target[7] = { 0x03000006, 0x400000, 0x52C000, 320, 240, 1280, 1280 };
	CHECK(send(fd, set_target, 7) < 0 && errno == EINVAL, "SET_TARGET refused");
	uint32_t draw_v2[6] = { 0x25000005, 0, 3, 0xFFFFFFFF, 0, 0 };
	CHECK(send(fd, draw_v2, 6) < 0 && errno == EINVAL, "DRAW_V2 without a layout refused");
	uint32_t odd[1] = { 0x00000000 };
	CHECK(write(fd, odd, 3) < 0 && errno == EINVAL, "length not a multiple of 4");

	/* an upload split across two writes (TEXTURE_UPLOAD 1x1) */
	uint32_t tex[5] = { 0x17000004, 7, 1, 1, 0xF0F00000 };
	CHECK(send(fd, tex, 2) == 8, "split upload, first part");
	CHECK(send(fd, tex + 2, 3) == 12, "split upload, rest");
	CHECK(ioctl(fd, VPU_IOC_WAIT_IDLE, 1000) == 0, "idle after upload");

	/* v1: clear to blue, a yellow triangle */
	uint32_t draw[] = {
		0x04000003, 3, 0x0000FFFF, 0x3F800000,
		0x1200000B, 20, 20, 0, 300, 40, 0, 150, 220, 0, 0xFFFF00, 255,
	};
	CHECK(send(fd, draw, sizeof draw / 4) == (int)sizeof draw, "clear + triangle");
	CHECK(ioctl(fd, VPU_IOC_WAIT_IDLE, 2000) == 0, "idle after draw");

	struct vpu_status st = { .clear = VPU_STATUS_STICKY };
	CHECK(ioctl(fd, VPU_IOC_STATUS, &st) == 0, "status");
	T("status %#x level %u", st.status, st.fifo_level);
	CHECK(!(st.status & (VPU_STATUS_COMMAND_ERROR | VPU_STATUS_TARGET_ERROR | VPU_STATUS_FIFO_OVERFLOW)), "no device error");

	/* double buffer: draw a second frame to the hidden plane, flip */
	CHECK(ioctl(fd, VPU_IOC_SET_DOUBLE_BUFFER, 1) == 0, "double buffer on");
	uint32_t back[] = { 0x04000003, 3, 0x00FF00FF, 0x3F800000,
		0x1200000B, 100, 30, 0, 310, 200, 0, 40, 230, 0, 0xFF00FF, 255 };
	CHECK(send(fd, back, sizeof back / 4) == (int)sizeof back, "draw to the hidden plane");
	CHECK(ioctl(fd, VPU_IOC_FLIP, 2000) == 0, "flip");
	/* leave the green frame in front for the dump */
	ioctl(fd, VPU_IOC_WAIT_IDLE, 2000);

	T("%s", fails ? "FAILED" : "PASSED");
	int hold = argc > 1 ? atoi(argv[1]) : 0;
	if (hold) sleep(hold);
	return fails != 0;
}
