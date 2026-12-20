/* libfnd for libgl and libsgc on Linux: /dev/vpu and /dev/sgc through the
 * drivers' ioctls (drivers/misc/cpt32-vpu.c, cpt32-sgc.c). Only what those
 * libraries need: the VPU requests of doc/spec_Foundation_API.md 9.9 and the
 * SGC requests of 9.3 are mapped onto write(), ioctl() and the mmap()ed client
 * heap. The console (display mode) does not exist here: its calls succeed and
 * do nothing. /dev/fb0 opened for reading is "not found" (libgl then does not
 * wait for VSync); opened for writing it is a stand-in that reports a 320x240
 * INDEX8 frame buffer and writes the CLUT through /dev/sgc (libsgc's
 * cpt_sgc_display_init). */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <foundation/fnd.h>
#include <foundation/vpu.h>
#include <foundation/fb.h>
#include <foundation/sgc.h>
#include <linux/cpt32_sgc.h>
#include <linux/cpt32_vpu.h>

#define CONSOLE_HANDLE 0x7C000001u
#define FB_HANDLE 0x7FB00001u

static volatile uint32_t *heap;
static uint32_t heap_bytes;
static fnd_handle vpu_fd = ~0u, sgc_fd = ~0u;
static int fb_open;

static fnd_status from_errno(void) {
    switch (errno) {
    case EAGAIN: return FND_E_WOULD_BLOCK;
    case EBUSY: return FND_E_BUSY;
    case ENODEV: return FND_E_NO_MEDIA;
    case EOPNOTSUPP: return FND_E_UNSUPPORTED;
    case EINVAL: return FND_E_BAD_ARG;
    case EACCES: return FND_E_ACCESS;
    case ETIMEDOUT: return FND_E_TIMEOUT;
    case ENOMEM: return FND_E_NO_MEMORY;
    default: return FND_E_IO;
    }
}

fnd_status fnd_file_open(const char *path, uint32_t flags, uint32_t mode, fnd_handle *out) {
    (void)mode;
    if (!strcmp(path, "/dev/fb0")) {
        if (!(flags & FND_OPEN_WRITE)) return FND_E_NOT_FOUND;
        if (fb_open) return FND_E_BUSY;
        fb_open = 1;
        *out = FB_HANDLE;
        return FND_OK;
    }
    if (!strcmp(path, "/dev/sgc")) {
        if (sgc_fd != ~0u) return FND_E_BUSY;
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) return from_errno();
        sgc_fd = (fnd_handle)fd;
        *out = sgc_fd;
        return FND_OK;
    }
    if (strcmp(path, "/dev/vpu")) return FND_E_NOT_FOUND;
    if (vpu_fd != ~0u) return FND_E_BUSY;
    int fd = open(path, (flags & FND_OPEN_WRITE) ? O_RDWR : O_RDONLY);
    if (fd < 0) return from_errno();
    struct vpu_info info;
    if (ioctl(fd, VPU_IOC_INFO, &info) < 0) {
        fnd_status st = from_errno();
        close(fd);
        return st;
    }
    if (flags & FND_OPEN_WRITE) {
        void *m = mmap(0, info.heap_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) {
            close(fd);
            return FND_E_NO_MEMORY;
        }
        heap = m;
        heap_bytes = info.heap_bytes;
    }
    vpu_fd = (fnd_handle)fd;
    *out = (fnd_handle)fd;
    return FND_OK;
}

fnd_status fnd_close(fnd_handle h) {
    if (h == FB_HANDLE) {
        fb_open = 0;
        return FND_OK;
    }
    if (h == sgc_fd) {
        close((int)h);
        sgc_fd = ~0u;
        return FND_OK;
    }
    if (h != vpu_fd) return FND_E_BAD_HANDLE;
    if (heap) munmap((void *)heap, heap_bytes);
    heap = 0;
    close((int)h);
    vpu_fd = ~0u;
    return FND_OK;
}

fnd_handle fnd_console(void) { return CONSOLE_HANDLE; }
void *fnd_mem_alloc(uint32_t size) { return malloc(size); }
void fnd_mem_free(void *p) { free(p); }

/* Foundation ticks are not milliseconds; libgl only waits forever or not at all. */
static uint32_t wait_ms(uint32_t ticks) { return ticks == FND_FOREVER ? ~0u : ticks; }

static fnd_status ioctl_status(int r) { return r < 0 ? from_errno() : FND_OK; }

static fnd_status sgc_call(uint32_t op, const uint32_t a[4], const void *data, uint32_t len, void *rep_data,
                           uint32_t rep_cap, fnd_msg *reply) {
    int fd = (int)sgc_fd;
    struct sgc_data d = {a[0], len, (uint64_t)(uintptr_t)data};
    switch (op) {
    case FND_ST_WRITE: {
        ssize_t n = write(fd, data, len);
        if (n < 0) return from_errno();
        reply->a0 = (uint32_t)n;
        return FND_OK;
    }
    case FND_SGC_GET_STATUS: {
        struct sgc_status st = {.clear = a[0]};
        fnd_sgc_status out;
        if (ioctl(fd, SGC_IOC_STATUS, &st) < 0) return from_errno();
        out = (fnd_sgc_status){st.id, st.control, st.status, st.fifo_used, st.fifo_free, st.output_gp};
        if (rep_cap < sizeof out) return FND_E_LIMIT;
        memcpy(rep_data, &out, sizeof out);
        reply->len = sizeof out;
        return FND_OK;
    }
    case FND_SGC_SET_OUTPUT: return ioctl_status(ioctl(fd, SGC_IOC_SET_OUTPUT, a[0]));
    case FND_SGC_RESET: return ioctl_status(ioctl(fd, SGC_IOC_RESET));
    case FND_SGC_FIFO_CLEAR: return ioctl_status(ioctl(fd, SGC_IOC_FIFO_CLEAR));
    case FND_SGC_SPRITE_INIT: {
        uint32_t count = a[0];
        if (ioctl(fd, SGC_IOC_SPRITE_INIT, &count) < 0) return from_errno();
        reply->a0 = count;
        return FND_OK;
    }
    case FND_SGC_SAT_WRITE: d.offset = a[0]; return ioctl_status(ioctl(fd, SGC_IOC_SAT_WRITE, &d));
    case FND_SGC_PATTERN_WRITE: return ioctl_status(ioctl(fd, SGC_IOC_PATTERN_WRITE, &d));
    case FND_SGC_POOL_WRITE: return ioctl_status(ioctl(fd, SGC_IOC_POOL_WRITE, &d));
    case FND_SGC_SET_RESOLUTION: return ioctl_status(ioctl(fd, SGC_IOC_SET_RESOLUTION, a[0]));
    case FND_SGC_SET_DOUBLE_BUFFER: return ioctl_status(ioctl(fd, SGC_IOC_SET_DOUBLE_BUFFER, a[0]));
    case FND_SGC_FLIP: return ioctl_status(ioctl(fd, SGC_IOC_FLIP, wait_ms(a[1])));
    case FND_SGC_SET_FORMAT: return ioctl_status(ioctl(fd, SGC_IOC_SET_FORMAT, a[0]));
    case FND_SGC_SET_TARGET: {
        struct sgc_target t = {a[0], a[1] & 0xFFFFu, a[1] >> 16, a[2]};
        return ioctl_status(ioctl(fd, SGC_IOC_SET_TARGET, &t));
    }
    case FND_SGC_SET_CLIP: {
        struct sgc_clip c = {a[0] & 0xFFFFu, a[0] >> 16, a[1] & 0xFFFFu, a[1] >> 16};
        return ioctl_status(ioctl(fd, SGC_IOC_SET_CLIP, &c));
    }
    default: return FND_E_UNSUPPORTED;
    }
}

/* The stand-in /dev/fb0 of libsgc's cpt_sgc_display_init. */
static fnd_status fb_call(uint32_t op, const uint32_t a[4], const void *data, uint32_t len, void *rep_data,
                          uint32_t rep_cap, fnd_msg *reply) {
    if (op == FND_FB_GET_INFO) {
        fnd_fb_info info = {320, 240, 320, 320 * 240, FND_FB_INDEX8, 256};
        if (rep_cap < sizeof info) return FND_E_LIMIT;
        memcpy(rep_data, &info, sizeof info);
        reply->len = sizeof info;
        return FND_OK;
    }
    if (op == FND_FB_CLUT_WRITE) {
        struct sgc_data d = {a[0], len, (uint64_t)(uintptr_t)data};
        if (sgc_fd == ~0u) return FND_E_BAD_HANDLE;
        return ioctl_status(ioctl((int)sgc_fd, SGC_IOC_SET_CLUT, &d));
    }
    return FND_E_UNSUPPORTED;
}

fnd_status fnd_call(fnd_handle h, uint32_t op, const uint32_t args[4], const void *data, uint32_t len,
                    void *rep_data, uint32_t rep_cap, fnd_msg *reply) {
    uint32_t a[4] = {0, 0, 0, 0};
    fnd_msg dummy;
    (void)rep_data;
    (void)rep_cap;
    if (!reply) reply = &dummy;
    memset(reply, 0, sizeof *reply);
    if (args) memcpy(a, args, sizeof a);
    if (h == CONSOLE_HANDLE) return FND_OK; /* display mode: nothing to switch */
    if (h == FB_HANDLE) return fb_call(op, a, data, len, rep_data, rep_cap, reply);
    if (h == sgc_fd) return sgc_call(op, a, data, len, rep_data, rep_cap, reply);
    if (h != vpu_fd) return FND_E_BAD_HANDLE;
    int fd = (int)h;
    switch (op) {
    case FND_ST_WRITE:
    case FND_VPU_WRITE_PART: {
        ssize_t n = write(fd, data, len);
        if (n < 0) return from_errno();
        reply->a0 = (uint32_t)n;
        return FND_OK;
    }
    case FND_VPU_GET_STATUS: {
        struct vpu_status st = {.clear = a[0]};
        int r = ioctl(fd, VPU_IOC_STATUS, &st);
        reply->a0 = st.status;
        reply->a1 = st.fifo_level;
        reply->a2 = st.fifo_words;
        return ioctl_status(r);
    }
    case FND_VPU_SET_OUTPUT: return ioctl_status(ioctl(fd, VPU_IOC_SET_OUTPUT, a[0]));
    case FND_VPU_RESET: return ioctl_status(ioctl(fd, VPU_IOC_RESET));
    case FND_VPU_WAIT_IDLE: return ioctl_status(ioctl(fd, VPU_IOC_WAIT_IDLE, wait_ms(a[1])));
    case FND_VPU_SET_RESOLUTION: return ioctl_status(ioctl(fd, VPU_IOC_SET_RESOLUTION, a[0]));
    case FND_VPU_SET_DOUBLE_BUFFER: return ioctl_status(ioctl(fd, VPU_IOC_SET_DOUBLE_BUFFER, a[0]));
    case FND_VPU_FLIP: return ioctl_status(ioctl(fd, VPU_IOC_FLIP, wait_ms(a[1])));
    case FND_VPU_SET_RECT: {
        struct vpu_rect r = {a[0], a[1], a[2], a[3]};
        return ioctl_status(ioctl(fd, VPU_IOC_SET_RECT, &r));
    }
    case FND_VPU_GET_INFO: {
        struct vpu_info info;
        if (ioctl(fd, VPU_IOC_INFO, &info) < 0) return from_errno();
        reply->a0 = info.heap_bytes;
        reply->a1 = info.caps;
        reply->a2 = info.limits;
        return FND_OK;
    }
    case FND_VPU_HEAP_WRITE: {
        const uint32_t *w = data;
        uint32_t off = a[0];
        if (!heap || (len | off) & 3u || off > heap_bytes || len > heap_bytes - off) return FND_E_BAD_ARG;
        for (uint32_t i = 0; i < len / 4u; ++i) heap[off / 4u + i] = w[i];
        reply->a0 = len;
        return FND_OK;
    }
    default:
        return FND_E_UNSUPPORTED;
    }
}
