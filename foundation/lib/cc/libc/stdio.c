/* Streams over libfnd. Output is buffered and written when the buffer is full,
 * at fclose and at exit. stdout is also written at a newline, and stderr after
 * every call. A file written line by line would cost one request per line. */
#include <errno.h>
#include <foundation/fnd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ERRORED 1
#define ENDED 2
#define UNBUFFERED 4
#define OWNED 8 /* fopen made it */
#define LINES 16 /* written at a newline */

struct __FILE {
    fnd_handle handle;
    int flags;
    int ungot; /* -1: none */
    uint32_t out_len;
    uint32_t in_pos, in_len;
    struct __FILE *next;
    unsigned char out[BUFSIZ];
    unsigned char in[BUFSIZ];
};

static FILE standard[3];
FILE *stdin, *stdout, *stderr;
static FILE *open_streams;

extern void (*__cc_flush_streams)(void);

static int fail(FILE *f, fnd_status status) {
    f->flags |= ERRORED;
    errno = -status;
    return EOF;
}

int fflush(FILE *f) {
    if (!f) {
        int result = 0;
        for (int i = 1; i < 3; ++i)
            result |= fflush(&standard[i]);
        for (FILE *p = open_streams; p; p = p->next)
            result |= fflush(p);
        return result;
    }
    if (f->out_len) {
        fnd_status status = fnd_write(f->handle, f->out, f->out_len, 0);
        f->out_len = 0;
        if (status != FND_OK)
            return fail(f, status);
    }
    return 0;
}

static void flush_all(void) { fflush(0); }

void __cc_stdio_init(void) {
    for (int i = 0; i < 3; ++i)
        standard[i].ungot = -1;
    standard[0].handle = fnd_std_in();
    standard[1].handle = fnd_std_out();
    standard[2].handle = fnd_std_err();
    standard[1].flags = LINES;
    standard[2].flags = UNBUFFERED;
    stdin = &standard[0];
    stdout = &standard[1];
    stderr = &standard[2];
    __cc_flush_streams = flush_all;
}

FILE *fopen(const char *path, const char *mode) {
    uint32_t flags = mode[0] == 'r' ? FND_OPEN_READ
                     : mode[0] == 'w' ? FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC
                     : mode[0] == 'a' ? FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_APPEND : 0;
    if (!flags) {
        errno = EINVAL;
        return 0;
    }
    if (strchr(mode, '+'))
        flags |= FND_OPEN_READ | FND_OPEN_WRITE;
    FILE *f = calloc(1, sizeof *f);
    if (!f)
        return 0;
    fnd_status status = fnd_file_open(path, flags, FND_MODE_DEFAULT, &f->handle);
    if (status != FND_OK) {
        errno = -status;
        free(f);
        return 0;
    }
    f->ungot = -1;
    f->flags = OWNED;
    f->next = open_streams;
    open_streams = f;
    return f;
}

int fclose(FILE *f) {
    int result = fflush(f);
    if (!(f->flags & OWNED))
        return result;
    for (FILE **p = &open_streams; *p; p = &(*p)->next)
        if (*p == f) {
            *p = f->next;
            break;
        }
    if (fnd_close(f->handle) != FND_OK)
        result = EOF;
    free(f);
    return result;
}

static void put(FILE *f, int c) {
    f->out[f->out_len++] = c;
    if (f->out_len == sizeof f->out || (c == '\n' && (f->flags & LINES)))
        fflush(f);
}

/* Writes what a stream that does not keep a buffer got during one call. */
void __cc_stream_done(FILE *f) {
    if (f->flags & UNBUFFERED)
        fflush(f);
}

void __cc_stream_put(FILE *f, int c) { put(f, c); }

size_t fwrite(const void *buffer, size_t size, size_t count, FILE *f) {
    const unsigned char *p = buffer;
    size_t n = size * count;
    if (f->flags & LINES) {
        for (size_t i = 0; i < n; ++i)
            put(f, p[i]);
    } else {
        for (size_t left = n; left;) {
            size_t room = sizeof f->out - f->out_len, k = left < room ? left : room;
            memcpy(f->out + f->out_len, p, k);
            f->out_len += k;
            p += k;
            left -= k;
            if (f->out_len == sizeof f->out)
                fflush(f);
        }
    }
    __cc_stream_done(f);
    return f->flags & ERRORED ? 0 : count;
}

int fputc(int c, FILE *f) {
    put(f, c);
    __cc_stream_done(f);
    return f->flags & ERRORED ? EOF : (unsigned char)c;
}

int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }

int fputs(const char *s, FILE *f) {
    while (*s)
        put(f, *s++);
    __cc_stream_done(f);
    return f->flags & ERRORED ? EOF : 0;
}

int puts(const char *s) {
    while (*s)
        put(stdout, *s++);
    put(stdout, '\n');
    return stdout->flags & ERRORED ? EOF : 0;
}

/* Reads with one request: a console gives what has been typed. */
static int fill(FILE *f) {
    if (f->flags & ENDED)
        return EOF;
    if (f == stdin)
        fflush(stdout);
    uint32_t args[4] = {sizeof f->in, 0, 0, 0};
    fnd_msg reply;
    fnd_status status = fnd_call(f->handle, FND_ST_READ, args, 0, 0, f->in, sizeof f->in, &reply);
    if (status < 0)
        return fail(f, status);
    f->in_pos = 0;
    f->in_len = reply.len;
    if (!reply.len) {
        f->flags |= ENDED;
        return EOF;
    }
    return 0;
}

int fgetc(FILE *f) {
    if (f->ungot >= 0) {
        int c = f->ungot;
        f->ungot = -1;
        return c;
    }
    if (f->in_pos == f->in_len && fill(f))
        return EOF;
    return f->in[f->in_pos++];
}

int getc(FILE *f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }

int ungetc(int c, FILE *f) {
    if (c == EOF || f->ungot >= 0)
        return EOF;
    f->flags &= ~ENDED;
    return f->ungot = (unsigned char)c;
}

size_t fread(void *buffer, size_t size, size_t count, FILE *f) {
    unsigned char *p = buffer;
    size_t n = size * count, done = 0;
    while (done < n) {
        if (f->ungot < 0 && f->in_pos < f->in_len) {
            size_t part = f->in_len - f->in_pos;
            if (part > n - done)
                part = n - done;
            memcpy(p + done, f->in + f->in_pos, part);
            f->in_pos += part;
            done += part;
            continue;
        }
        int c = fgetc(f);
        if (c == EOF)
            break;
        p[done++] = c;
    }
    return size ? done / size : 0;
}

char *fgets(char *s, int size, FILE *f) {
    int n = 0;
    while (n + 1 < size) {
        int c = fgetc(f);
        if (c == EOF)
            break;
        s[n++] = c;
        if (c == '\n')
            break;
    }
    if (!n)
        return 0;
    s[n] = 0;
    return s;
}

int feof(FILE *f) { return !!(f->flags & ENDED); }
int ferror(FILE *f) { return !!(f->flags & ERRORED); }
void clearerr(FILE *f) { f->flags &= ~(ENDED | ERRORED); }

int remove(const char *path) {
    fnd_status status = fnd_file_delete(path);
    if (status < 0) {
        errno = -status;
        return -1;
    }
    return 0;
}

void perror(const char *prefix) {
    if (prefix && *prefix) {
        fputs(prefix, stderr);
        fputs(": ", stderr);
    }
    fputs(strerror(errno), stderr);
    fputs("\n", stderr);
}
