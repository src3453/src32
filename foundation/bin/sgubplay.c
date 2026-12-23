#include "cmd.h"
#include <foundation/sgu.h>
#include <cpt32/sgub.h>

#define MAX_STREAM 0x00E00000u
/* The player batches a frame's writes: consecutive small writes are collected as runs
 * (see fnd_sgu_write_runs) and sent in one kernel call after each sgub_step, instead of a
 * seek and a write per operation. Order and contents are unchanged. */
#define BATCH_MAX FND_IPC_MAX_DATA
#define SMALL_WRITE 256u
typedef struct {
    fnd_handle handle; fnd_status error; uint32_t position;
    uint8_t batch[BATCH_MAX];
    uint32_t used, run_at, run_len, run_end; /* run_at: header index of the open run (used when run_len) */
} sound_output;

static void sound_flush(sound_output *out) {
    if (!out->used) return;
    if (out->error == FND_OK) {
        uint32_t done = 0;
        out->error = fnd_sgu_write_runs(out->handle, out->batch, out->used, &done);
        if (out->error == FND_OK && done != out->used) out->error = FND_E_IO;
    }
    out->used = 0; out->run_len = 0;
}

/* The shared parser validates the complete file before calling this. Open
 * lazily so invalid/unsupported files do not even silence the current SGU. */
static int32_t sound_write(void *context, uint8_t target, uint32_t address,
                           const uint8_t *data, uint32_t size) {
    sound_output *out = context;
    if (out->error < 0) return out->error;
    if (!out->handle)
        out->error = fnd_file_open("/dev/sgu", FND_OPEN_WRITE, FND_MODE_DEFAULT, &out->handle);
    uint32_t offset = target == 2 ? FND_SGU_PCM + address : target * 0x1000u + address;
    if (size <= SMALL_WRITE && out->error == FND_OK) {
        if (out->run_len && offset == out->run_end && out->run_len + size <= 0xFFFFu &&
            out->used + size <= BATCH_MAX) {
            for (uint32_t i = 0; i < size; ++i) out->batch[out->used++] = data[i];
            out->run_len += size; out->run_end += size;
            out->batch[out->run_at + 4] = (uint8_t)(out->run_len >> 8);
            out->batch[out->run_at + 5] = (uint8_t)out->run_len;
            return out->error;
        }
        if (out->used + 6u + size > BATCH_MAX) sound_flush(out);
        out->run_at = out->used;
        out->batch[out->used++] = (uint8_t)(offset >> 24); out->batch[out->used++] = (uint8_t)(offset >> 16);
        out->batch[out->used++] = (uint8_t)(offset >> 8);  out->batch[out->used++] = (uint8_t)offset;
        out->batch[out->used++] = (uint8_t)(size >> 8); out->batch[out->used++] = (uint8_t)size;
        for (uint32_t i = 0; i < size; ++i) out->batch[out->used++] = data[i];
        out->run_len = size; out->run_end = offset + size;
        return out->error;
    }
    sound_flush(out);                                  /* big transfers keep their order */
    if (out->error == FND_OK && out->position != offset) {
        out->error = fnd_sgu_seek(out->handle, offset);
        if (out->error == FND_OK) out->position = offset;
    }
    while (size && out->error == FND_OK) {
        uint32_t n = size < FND_IPC_MAX_DATA ? size : FND_IPC_MAX_DATA, put = 0;
        out->error = fnd_write(out->handle, data, n, &put);
        if (out->error == FND_OK && (!put || put > n)) out->error = FND_E_IO;
        if (out->error < 0) break;
        data += put; size -= put; out->position += put;
    }
    return out->error;
}

static sgub_status_t sound_step(sound_output *out) {
    sgub_status_t result = sgub_step();
    sound_flush(out);
    return result;
}

static fnd_status load(const char *path, uint8_t **bytes, uint32_t *size) {
    fnd_handle h;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    if (st < 0) return st;
    fnd_stat_t stat;
    st = fnd_stream_stat(h, &stat);
    if (st == FND_OK && (stat.type != FND_TYPE_FILE || stat.size_hi ||
                         stat.size_lo < 20u || stat.size_lo > MAX_STREAM)) st = FND_E_FORMAT;
    if (st == FND_OK) {
        *size = stat.size_lo;
        *bytes = fnd_mem_alloc(*size);
        if (!*bytes) st = FND_E_NO_MEMORY;
    }
    uint32_t pos = 0;
    while (st == FND_OK && pos < *size) {
        uint32_t got = 0, n = *size - pos;
        if (n > FND_IPC_MAX_DATA) n = FND_IPC_MAX_DATA;
        st = fnd_read(h, *bytes + pos, n, &got);
        if (st == FND_OK && (!got || got > n)) st = FND_E_FORMAT;
        pos += got;
    }
    if (st == FND_OK) {
        uint8_t extra; uint32_t got = 0;
        st = fnd_read(h, &extra, 1, &got);
        if (st == FND_OK && got) st = FND_E_FORMAT;
    }
    fnd_status closed = fnd_close(h);
    return st == FND_OK ? closed : st;
}

#define PROC_EXITED 2u /* the state word of a FND_INFO_PROCESSES record */

/* Whether the process pid is still running (-b: the player ends with the program that started it). */
static int running(uint32_t pid) {
    static uint32_t list[16u * FND_PROCINFO_BYTES / 4u]; /* every process record (FND_MAX_PROCS) */
    int32_t size = fnd_sys_info(FND_INFO_PROCESSES, list, sizeof list);
    for (int32_t i = 0; i * 4 < size; i += FND_PROCINFO_BYTES / 4u)
        if (list[i] == pid) return list[i + 2] != PROC_EXITED;
    return size < 0; /* cannot tell: keep playing */
}

static int32_t sgubplay(uint32_t argc) {
    /* -b: background music of another program (advge): no messages, the keyboard is left alone,
     * and it stops when the parent process ends. */
    int background = argc == 3 && fnd_argv(1)[0] == '-' && fnd_argv(1)[1] == 'b' && !fnd_argv(1)[2];
    if (argc != 2 && !background) return cmd_usage("sgubplay FILE");
    const char *path = fnd_argv(argc - 1);
    uint32_t parent = 0, checked = 0;
    if (background) {
        uint32_t self[2] = {0, 0};
        if (fnd_sys_info(FND_INFO_SELF, self, sizeof self) > 0) parent = self[1];
    }
    uint32_t hz = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_HZ);
    if (hz < 60 || hz > 1000000u) return cmd_report("sgubplay", 0, FND_E_BAD_ARG);
    uint8_t *bytes = 0; uint32_t size = 0;
    uint32_t t_start = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO), t_loaded, t_ready;
    fnd_status st = load(path, &bytes, &size);
    t_loaded = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    static sound_output sound;
    sound.handle = 0; sound.error = FND_OK; sound.position = 0; sound.used = 0; sound.run_len = 0;
    sgub_output_t output = {&sound, 7u, sound_write};
    sgub_status_t result = SGUB_STATUS_ERROR_STATE;
    if (st == FND_OK) {
        result = sgub_init_output(bytes, size, &output);
        if (result < 0) st = sound.error < 0 ? sound.error :
            result == SGUB_STATUS_ERROR_TARGET ? FND_E_UNSUPPORTED : FND_E_FORMAT;
    }
    sound_flush(&sound);
    if (st == FND_OK && sound.error < 0) st = sound.error;
    t_ready = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    if (st == FND_OK) {
        if (!background) { cmd_out("sgubplay: playing "); cmd_out(path); cmd_out(" (Esc/q to stop)\n"); }
        result = sound_step(&sound); /* frame zero follows initialization */
    }
    uint32_t last = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    /* Frame clock in 1/48,000,000 s (the unit of frame_period, independent of
     * the system clock): VSync streams run at 60 Hz (800000),
     * SGUB v4 streams at their frame period. */
    uint64_t period = sgub_state()->frame_period ? sgub_state()->frame_period : 800000u;
    uint64_t frame_cost = (uint64_t)hz * period, phase = 0;
    while (st == FND_OK && result >= 0 && result != SGUB_STATUS_COMPLETE) {
        if (!background) {
            fnd_key_t key;
            fnd_status ks = fnd_con_pollkey(&key);
            if (ks < 0) { st = ks; break; }
            if (ks == FND_OK && (key.code == FND_KEY_ESC ||
                (key.code == FND_KEY_CHAR && (key.ch == 'q' || key.ch == 'Q')))) break;
        }
        uint32_t now = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO), elapsed = now - last;
        last = now;
        if (background && parent && now - checked >= hz) { /* once a second */
            checked = now;
            if (!running(parent)) break;
        }
        /* Bound catch-up and avoid overflow after a long stall; never derive
         * frame timing from CPU cycles or generate an independent IRQ. */
        if (elapsed > hz) elapsed = hz;
        phase += (uint64_t)elapsed * 48000000u;
        if (phase > (uint64_t)hz * 48000000u) phase = (uint64_t)hz * 48000000u;
        /* Poll the keyboard between every frame, including catch-up frames. */
        if (phase >= frame_cost) {
            phase -= frame_cost;
            result = sound_step(&sound);
            if (sound.error < 0) st = sound.error;
        }
        if (result >= 0 && result != SGUB_STATUS_COMPLETE && phase < frame_cost) st = fnd_sys_sleep(1);
    }
    if (result < 0 && st == FND_OK) st = sound.error < 0 ? sound.error : FND_E_IO;
    /* Closing (also on process kill) silences both SGUs in the driver. */
    if (sound.handle) {
        fnd_status closed = fnd_close(sound.handle);
        if (st == FND_OK) st = closed;
    }
    fnd_mem_free(bytes);
    if (st < 0) return cmd_report("sgubplay", path, st);
    if (!background) {
        cmd_out(result == SGUB_STATUS_COMPLETE ? "sgubplay: complete\n" : "sgubplay: stopped\n");
        uint32_t t_end = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
        cmd_out("sgubplay: ticks load "); cmd_out_dec((int32_t)(t_loaded - t_start), 0);
        cmd_out(" init "); cmd_out_dec((int32_t)(t_ready - t_loaded), 0);
        cmd_out(" play "); cmd_out_dec((int32_t)(t_end - t_ready), 0);
        cmd_out(" frames "); cmd_out_dec((int32_t)sgub_state()->frame_index, 0);
        cmd_out(" (tick = 10 ms)\n");
    }
    return FND_OK;
}
CMD_MAIN(sgubplay)
