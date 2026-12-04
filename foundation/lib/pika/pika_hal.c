/* Foundation implementation of the PikaPlatform.c port hooks
 * (doc/spec_Foundation_pikapython.md). pika_platform.c is a fork of the
 * upstream file that forwards the host-facing hooks here; pika_libc.c
 * supplies the libc names those hooks and the core call. */
#include <foundation/fnd.h>
#include <foundation/sys.h>
#include <stdio.h>

#include "PikaCompiler.h"
#include "TinyObj.h"
#include "PikaPlatform.h"
#include "pika_hal.h"

struct pika_file {
    fnd_handle handle;
    uint32_t flags;
    int eof;
};

/* stdout is only passed to pika_platform_fflush by panic paths; it is never
 * dereferenced. Keep these in BSS: a WAL data block cannot hold an address. */
FILE *stdin;
FILE *stdout;
FILE *stderr;

static void write_all(const char *text, uint32_t size) {
    while (size) {
        uint32_t put = 0;
        fnd_status status = fnd_write(fnd_std_out(), text, size, &put);
        if (status < 0 || put == 0)
            return;
        text += put;
        size -= put;
    }
}

static void write_cstr(const char *text) {
    uint32_t size = 0;
    while (text[size])
        ++size;
    write_all(text, size);
}

/* Each block carries its size so realloc can copy it. The wrapper keeps the
 * allocation 8-byte aligned. */
static void *heap_alloc(uint32_t size) {
    uint32_t *block = fnd_mem_alloc(size + 8u);
    if (!block)
        return 0;
    block[0] = size;
    /* PikaPython allocates many scratch buffers without initializing them and
     * then measures them as C strings; the host allocator's fresh pages hide
     * that. Zero the payload so the parser sees the same empty buffers. */
    pika_platform_memset(block + 2, 0, size);
    return block + 2;
}

static void heap_free(void *pointer) {
    if (pointer)
        fnd_mem_free((uint32_t *)pointer - 2);
}

void *pika_fnd_malloc(size_t size) {
    if (size > 0x7FFFFFF0u)
        return 0;
    return heap_alloc((uint32_t)size);
}

void pika_fnd_free(void *pointer) { heap_free(pointer); }

void *pika_fnd_realloc(void *pointer, size_t size) {
    if (!pointer)
        return pika_fnd_malloc(size);
    uint32_t old = ((uint32_t *)pointer)[-2];
    void *fresh = pika_fnd_malloc(size);
    if (!fresh)
        return 0;
    uint32_t copy = old < size ? old : (uint32_t)size;
    pika_platform_memcpy(fresh, pointer, copy);
    pika_fnd_free(pointer);
    return fresh;
}

/* libc names used by the remaining weak-default bodies. */
void *malloc(size_t size) { return pika_fnd_malloc(size); }
void free(void *pointer) { pika_fnd_free(pointer); }
void *calloc(size_t count, size_t size) {
    size_t total = count * size;
    void *pointer = pika_fnd_malloc(total);
    if (pointer)
        pika_platform_memset(pointer, 0, total);
    return pointer;
}
void *realloc(void *pointer, size_t size) { return pika_fnd_realloc(pointer, size); }

int pika_fnd_putchar(char ch) {
    write_all(&ch, 1);
    return (unsigned char)ch;
}

int pika_fnd_fflush(void *stream) {
    (void)stream;
    return 0;
}

char pika_fnd_getchar(void) {
    /* The console's RAW byte stream drops Enter and Backspace (they are key
     * codes, not bytes); read keys and translate the line-editor subset. */
    static char pending[4];
    static uint32_t pending_len, pending_pos;
    if (pending_pos < pending_len)
        return pending[pending_pos++];
    fnd_key_t key;
    if (fnd_con_getkey(&key) < 0)
        return 0;
    pending_pos = pending_len = 0;
    if (key.code == FND_KEY_ENTER) {
        pending[0] = '\n';
        pending_len = 1;
    } else if (key.code == FND_KEY_BACKSPACE || key.code == FND_KEY_DELETE) {
        pending[0] = '\b';
        pending_len = 1;
    } else if (key.code == FND_KEY_ESC) {
        pending[0] = 0x1b;
        pending_len = 1;
    } else if (key.code == FND_KEY_TAB) {
        pending[0] = '\t';
        pending_len = 1;
    } else if (key.code == FND_KEY_CHAR) {
        uint32_t cp = key.ch;
        if (cp < 0x80u) {
            pending[0] = (char)cp;
            pending_len = 1;
        } else if (cp < 0x800u) {
            pending[0] = (char)(0xC0u | (cp >> 6));
            pending[1] = (char)(0x80u | (cp & 0x3Fu));
            pending_len = 2;
        } else if (cp < 0x10000u) {
            pending[0] = (char)(0xE0u | (cp >> 12));
            pending[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            pending[2] = (char)(0x80u | (cp & 0x3Fu));
            pending_len = 3;
        } else {
            pending[0] = (char)(0xF0u | (cp >> 18));
            pending[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            pending[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            pending[3] = (char)(0x80u | (cp & 0x3Fu));
            pending_len = 4;
        }
    } else {
        return 0;
    }
    return pending[pending_pos++];
}

int pika_fnd_getchar_nonblocking(char *ch) {
    (void)ch;
    return -1;
}

int pika_fnd_repl_recv(uint8_t *buffer, size_t size, uint32_t timeout) {
    (void)timeout;
    for (size_t i = 0; i < size; ++i)
        buffer[i] = (uint8_t)pika_fnd_getchar();
    return (int)size;
}

void pika_fnd_vprintf(char *format, va_list args) {
    char small[512];
    va_list copy;
    va_copy(copy, args);
    int needed = vsnprintf(small, sizeof small, format, copy);
    va_end(copy);
    if (needed < 0)
        return;
    if ((size_t)needed < sizeof small) {
        write_all(small, (uint32_t)needed);
        return;
    }
    char *buffer = pika_fnd_malloc((size_t)needed + 1u);
    if (!buffer) {
        write_all(small, (uint32_t)(sizeof small - 1u));
        return;
    }
    vsnprintf(buffer, (size_t)needed + 1u, format, args);
    write_all(buffer, (uint32_t)needed);
    pika_fnd_free(buffer);
}

int pika_fnd_vsnprintf(char *buffer, size_t size, const char *format, va_list args) {
    return vsnprintf(buffer, size, format, args);
}

char *pika_fnd_strdup(const char *text) {
    size_t size = strlen(text) + 1u;
    char *copy = pika_fnd_malloc(size);
    if (copy)
        pika_platform_memcpy(copy, text, size);
    return copy;
}

int64_t pika_fnd_get_tick(void) {
    uint32_t hz = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_HZ);
    uint64_t ticks = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    ticks |= (uint64_t)(uint32_t)fnd_sys_time_get(FND_TIME_TICK_HI) << 32;
    if (!hz)
        return (int64_t)ticks;
    return (int64_t)(ticks * 1000u / hz);
}

void pika_fnd_sleep_ms(uint32_t ms) {
    uint32_t hz = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_HZ);
    if (!hz)
        hz = 100u;
    uint32_t ticks = (ms * hz + 999u) / 1000u;
    if (ticks)
        fnd_sys_sleep(ticks);
    else
        fnd_sys_yield();
}

void pika_fnd_sleep_us(uint32_t us) {
    if (us >= 1000u)
        pika_fnd_sleep_ms(us / 1000u);
}

time_t time(time_t *out) {
    uint64_t seconds = (uint32_t)fnd_sys_time_get(FND_TIME_RTC_LO);
    seconds |= (uint64_t)(uint32_t)fnd_sys_time_get(FND_TIME_RTC_HI) << 32;
    if (out)
        *out = (time_t)seconds;
    return (time_t)seconds;
}

void pika_fnd_clear(void) { write_cstr("\033[2J\033[H"); }

void pika_fnd_reboot(void) { fnd_exit(0); }

static uint32_t open_flags(const char *mode) {
    uint32_t access = FND_OPEN_READ;
    for (const char *p = mode; *p; ++p) {
        if (*p == 'w') {
            access = FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC;
            break;
        }
        if (*p == 'a') {
            access = FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_APPEND;
            break;
        }
        if (*p == '+')
            access |= FND_OPEN_READ | FND_OPEN_WRITE;
    }
    return access;
}

FILE *pika_fnd_fopen(const char *path, const char *mode) {
    fnd_handle handle = 0;
    if (fnd_file_open(path, open_flags(mode), FND_MODE_DEFAULT, &handle) < 0)
        return 0;
    struct pika_file *file = heap_alloc(sizeof *file);
    if (!file) {
        fnd_close(handle);
        return 0;
    }
    file->handle = handle;
    file->flags = open_flags(mode);
    file->eof = 0;
    return (FILE *)file;
}

int pika_fnd_fclose(FILE *stream) {
    struct pika_file *file = (struct pika_file *)stream;
    if (!file)
        return -1;
    fnd_status status = fnd_close(file->handle);
    heap_free(file);
    return status < 0 ? -1 : 0;
}

size_t pika_fnd_fread(void *pointer, size_t size, size_t count, FILE *stream) {
    struct pika_file *file = (struct pika_file *)stream;
    if (!file || !size || !count)
        return 0;
    uint32_t want = (size > 0xFFFFFFFFu / count) ? 0xFFFFFFFFu : (uint32_t)(size * count);
    uint32_t got = 0;
    fnd_status status = fnd_read(file->handle, pointer, want, &got);
    file->eof = status < 0 || got < want;
    return got / size;
}

size_t pika_fnd_fwrite(const void *pointer, size_t size, size_t count, FILE *stream) {
    struct pika_file *file = (struct pika_file *)stream;
    if (!file || !size || !count)
        return 0;
    uint32_t want = (size > 0xFFFFFFFFu / count) ? 0xFFFFFFFFu : (uint32_t)(size * count);
    uint32_t put = 0;
    if (fnd_write(file->handle, pointer, want, &put) < 0)
        return 0;
    return put / size;
}

int pika_fnd_fseek(FILE *stream, long offset, int whence) {
    struct pika_file *file = (struct pika_file *)stream;
    if (!file)
        return -1;
    uint32_t args[4] = {(uint32_t)whence, (uint32_t)((uint64_t)offset >> 32),
                        (uint32_t)offset, 0};
    fnd_msg reply;
    if (fnd_call(file->handle, FND_ST_SEEK, args, 0, 0, 0, 0, &reply) < 0)
        return -1;
    file->eof = 0;
    return 0;
}

long pika_fnd_ftell(FILE *stream) {
    struct pika_file *file = (struct pika_file *)stream;
    if (!file)
        return -1;
    uint32_t args[4] = {FND_SEEK_CUR, 0, 0, 0};
    fnd_msg reply;
    if (fnd_call(file->handle, FND_ST_SEEK, args, 0, 0, 0, 0, &reply) < 0)
        return -1;
    return (long)reply.a1;
}

/* PikaStdData_FILEIO.c references these in its /pikafs/ branch; the
 * in-process compiler is disabled (PIKA_EXEC_ENABLE=0). */
pikafs_FILE *pikafs_fopen(char *file_name, char *mode) {
    (void)file_name;
    (void)mode;
    return 0;
}
pikafs_FILE *pikafs_fopen_pack(char *pack_name, char *file_name) {
    (void)pack_name;
    (void)file_name;
    return 0;
}
int pikafs_fread(void *buffer, size_t size, size_t count, pikafs_FILE *file) {
    (void)buffer;
    (void)size;
    (void)count;
    (void)file;
    return 0;
}
int pikafs_fwrite(void *buffer, size_t size, size_t count, pikafs_FILE *file) {
    (void)buffer;
    (void)size;
    (void)count;
    (void)file;
    return 0;
}
int pikafs_fclose(pikafs_FILE *file) {
    (void)file;
    return 0;
}

/* PikaCompiler.c is not linked (it carries host FILE state); the REPL and
 * source execution do not load module bytecode files. */
int LibObj_loadLibraryFile(LibObj *self, char *file_name) {
    (void)self;
    (void)file_name;
    return -1;
}
int LibObj_loadLibrary(LibObj *self, uint8_t *library_bytes) {
    (void)self;
    (void)library_bytes;
    return 0;
}
void LibObj_printModules(LibObj *self) { (void)self; }
PikaObj *LibObj_getModule(LibObj *self, char *module_name) {
    (void)self;
    (void)module_name;
    return 0;
}
char *LibObj_redirectModule(LibObj *self, Args *buffs, char *module_name) {
    (void)self;
    (void)buffs;
    return module_name;
}
PikaMaker *New_PikaMaker(void) { return 0; }
void pikaMaker_setPWD(PikaMaker *self, char *pwd) { (void)self; (void)pwd; }
PIKA_RES pikaMaker_compileModuleWithDepends(PikaMaker *self, char *module_name) {
    (void)self;
    (void)module_name;
    return PIKA_RES_ERR_OPERATION_FAILED;
}
PIKA_RES _do_pikaMaker_linkCompiledModules(PikaMaker *self, char *lib_name, pika_bool gen_c_array) {
    (void)self;
    (void)lib_name;
    (void)gen_c_array;
    return PIKA_RES_ERR_OPERATION_FAILED;
}
void pikaMaker_deinit(PikaMaker *self) { (void)self; }
LibObj *New_LibObj(Args *args) { return (LibObj *)New_TinyObj(args); }
const char magic_code_pyo[] = {0x0f, 'p', 'y', 'o'};
