/* Guest file I/O times through fs -> disk -> blk_io -> IDC (bench_disk.py).
 * One line per case: "DB <name> <bytes> <elapsed> <kernel> <idle>", the last
 * three in 48 MHz ticks (sys_info CPU_TIME, modulo 2^32). */
#include "cmd.h"

#define CHUNK FND_IPC_MAX_DATA
#define FILE_BYTES (64u * 1024u)
#define SMALL_FILES 8u

static uint32_t before[4] __attribute__((aligned(4))); /* elapsed, kernel, idle, hz */

static void start(void) { fnd_sys_info(FND_INFO_CPU, before, sizeof before); }

static void stop(const char *name, uint32_t bytes) {
    uint32_t after[4] __attribute__((aligned(4)));
    fnd_sys_info(FND_INFO_CPU, after, sizeof after);
    cmd_out("DB ");
    cmd_out(name);
    cmd_out(" ");
    cmd_out_dec((int32_t)bytes, 0);
    for (uint32_t i = 0; i < 3u; ++i) {
        cmd_out(" ");
        cmd_out_dec((int32_t)(after[i] - before[i]), 0);
    }
    cmd_out("\n");
}

static int32_t read_file(const char *name, const char *path, uint8_t *buf) {
    fnd_handle h;
    uint32_t total = 0, got = 0;
    start();
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    if (st != FND_OK)
        return cmd_report("bench_disk", path, st);
    while ((st = fnd_read(h, buf, CHUNK, &got)) == FND_OK && got)
        total += got;
    fnd_close(h);
    stop(name, total);
    return st;
}

static int32_t write_file(const char *name, const char *path, uint8_t *buf, uint32_t bytes, uint32_t chunk) {
    fnd_handle h;
    start();
    fnd_status st = fnd_file_open(path, FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC,
                                  FND_MODE_DEFAULT, &h);
    if (st != FND_OK)
        return cmd_report("bench_disk", path, st);
    for (uint32_t done = 0; done < bytes && st == FND_OK; done += chunk)
        st = fnd_write(h, buf, chunk, 0);
    fnd_close(h);
    stop(name, bytes);
    return st;
}

/* Program start: spawn, load the WAX and its WALs, run to exit. */
static void run_program(const char *name, const char *path) {
    const char *argv[] = {path};
    fnd_exec_t ex = {1u, argv, 0, 0, 0, 0, 0, 0};
    fnd_handle child;
    int32_t code;
    start();
    fnd_status st = fnd_proc_exec(path, &ex, &child);
    if (st != FND_OK) {
        cmd_report("bench_disk", path, st);
        return;
    }
    fnd_proc_wait(child, &code);
    fnd_close(child);
    stop(name, 0u);
}

static int32_t bench(uint32_t argc) {
    (void)argc;
    uint8_t *buf = fnd_mem_alloc(CHUNK);
    if (!buf)
        return FND_E_NO_MEMORY;
    for (uint32_t i = 0; i < CHUNK; ++i)
        buf[i] = (uint8_t)i;
    run_program("exec-echo", "/bin/echo.wax");
    run_program("exec-echo-again", "/bin/echo.wax");
    run_program("exec-uxn", "/bin/uxn.wax");
    run_program("exec-uxn-again", "/bin/uxn.wax");
    read_file("read-cold", "/lib/pika.1.wal", buf);
    read_file("read-again", "/lib/gui.1.wal", buf);
    read_file("read-cached", "/lib/gui.1.wal", buf);
    write_file("write-4k-chunks", "/bench.bin", buf, FILE_BYTES, CHUNK);
    write_file("overwrite", "/bench.bin", buf, FILE_BYTES, CHUNK);
    write_file("write-512-chunks", "/bench2.bin", buf, 8u * 1024u, 512u);
    char path[] = "/s0";
    start();
    for (uint32_t i = 0; i < SMALL_FILES; ++i) {
        fnd_handle h;
        path[2] = (char)('0' + i);
        if (fnd_file_open(path, FND_OPEN_WRITE | FND_OPEN_CREATE, FND_MODE_DEFAULT, &h) == FND_OK) {
            fnd_write(h, buf, 100u, 0);
            fnd_close(h);
        }
    }
    stop("create-8-small", 800u);
    start();
    for (uint32_t i = 0; i < SMALL_FILES; ++i) {
        path[2] = (char)('0' + i);
        fnd_file_delete(path);
    }
    stop("delete-8-small", 0u);
    return FND_OK;
}

CMD_MAIN(bench)
