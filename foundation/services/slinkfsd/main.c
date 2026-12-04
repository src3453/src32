/* slinkfsd: the board's file server on the SLINK FILE channel
 * (doc/spec_SLINK.md §10), a boot module with FND_CAP_SVC (opening
 * dev.slinkfs needs it). One read of /dev gives one CFP request
 * (doc/spec_NET_FP.md §3–§7); the answer is one write. The one export,
 * "root", is the whole file system with UID 0, without /dev, /os and /net.
 *
 * A fid holds an absolute path and, when open, the fs stream, so permissions,
 * BUSY and consistency are left to the fs service. A HELLO or a lost host
 * connection (a read with a0 = 1) drops every fid. */
#include <foundation/fnd.h>
#include <foundation/sys.h>

#include "name.h"

#define FIDS 32u
#define PATH_MAX_BYTES 1024u
#define IOUNIT 960u
#define BODY_MAX 980u
#define NAME_WIRE_MAX 900u
#define WALK_MAX 16u
#define NOFID 0xFFFFFFFFu
#define MESSAGE_MAX 1056u /* SLINK's MTU */

#define T_HELLO 0x01u
#define T_ATTACH 0x10u
#define T_WALK 0x11u
#define T_CLUNK 0x12u
#define T_OPEN 0x13u
#define T_CREATE 0x14u
#define T_READ 0x15u
#define T_WRITE 0x16u
#define T_READDIR 0x17u
#define T_STAT 0x18u
#define T_SETATTR 0x19u
#define T_REMOVE 0x1Au
#define T_RENAME 0x1Bu
#define T_SYNC 0x1Cu
#define T_STATFS 0x1Du
#define R_ERROR 0xFFu

#define QID_FILE 1u
#define QID_DIR 2u
#define SET_MODE 1u
#define SET_UID 2u
#define SET_SIZE 4u
#define SET_MTIME 8u

enum { FID_FREE, FID_WALKED, FID_FILE, FID_DIR };

typedef struct {
    uint32_t state, number;
    uint32_t flags;      /* FND_OPEN_* of an open file */
    fnd_handle stream;   /* FID_FILE, FID_DIR */
    uint32_t len;        /* of path; 1 for the root "/" */
    char path[PATH_MAX_BYTES];
} fid_t;

static fid_t fids[FIDS];
static uint32_t hello;
static uint8_t request[MESSAGE_MAX] __attribute__((aligned(4)));
static uint8_t answer[4u + BODY_MAX + 4u] __attribute__((aligned(4)));

/* READDIR: one listing is buffered at a time. Another fid (or an earlier
 * cookie) rewinds the stream and skips forward. */
static uint8_t listing[FND_IPC_MAX_DATA] __attribute__((aligned(4)));
static struct {
    fid_t *owner;
    uint32_t used, pos, index; /* index: entries given out or skipped for good */
} dc;

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void wr16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static void copy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

/* ---- fids ---- */

static fid_t *fid_find(uint32_t number) {
    for (uint32_t i = 0; i < FIDS; ++i)
        if (fids[i].state != FID_FREE && fids[i].number == number) return &fids[i];
    return 0;
}

/* A fid in one of the states of `mask` (bit n: state n). */
static fnd_status fid_get(uint32_t number, uint32_t mask, fid_t **out) {
    fid_t *f = fid_find(number);
    if (!f) return FND_E_BAD_HANDLE;
    if (!(mask & (1u << f->state))) return FND_E_BAD_ARG;
    *out = f;
    return FND_OK;
}
#define WALKED (1u << FID_WALKED)
#define OPEN_FILE (1u << FID_FILE)
#define OPEN_DIR (1u << FID_DIR)
#define ANY (WALKED | OPEN_FILE | OPEN_DIR)

/* `number` may be given to a new fid: unused, or the one being replaced. */
static fnd_status fid_free_number(uint32_t number, const fid_t *replacing, fid_t **slot) {
    if (number == NOFID) return FND_E_BAD_ARG;
    fid_t *old = fid_find(number);
    if (old) {
        if (old != replacing) return FND_E_EXISTS;
        *slot = old;
        return FND_OK;
    }
    for (uint32_t i = 0; i < FIDS; ++i) {
        if (fids[i].state == FID_FREE) {
            *slot = &fids[i];
            return FND_OK;
        }
    }
    return FND_E_LIMIT;
}

static void fid_drop(fid_t *f) {
    if (f->state == FID_FILE || f->state == FID_DIR) fnd_sys_handle_close(f->stream);
    if (dc.owner == f) dc.owner = 0;
    f->state = FID_FREE;
}

static void drop_all(void) {
    for (uint32_t i = 0; i < FIDS; ++i)
        if (fids[i].state != FID_FREE) fid_drop(&fids[i]);
    hello = 0;
}

/* ---- paths ---- */

/* The names the host never sees (§10.1), compared as fs compares names. */
static int hidden_at_root(const uint8_t *name, uint32_t n) {
    return fnd_name_key_equal(name, n, (const uint8_t *)"dev", 3) ||
           fnd_name_key_equal(name, n, (const uint8_t *)"os", 2) ||
           fnd_name_key_equal(name, n, (const uint8_t *)"net", 3);
}

/* Appends a checked name to path. */
static fnd_status path_add(char *path, uint32_t *len, const uint8_t *name, uint32_t n) {
    uint32_t chars;
    fnd_status st = fnd_name_check(name, n, &chars);
    if (st != FND_OK) return st;
    if (*len == 1u && hidden_at_root(name, n)) return FND_E_NOT_FOUND;
    uint32_t at = *len == 1u ? 1u : *len + 1u;
    if (at + n > PATH_MAX_BYTES) return FND_E_NAME_TOO_LONG;
    if (*len > 1u) path[*len] = '/';
    copy(path + at, name, n);
    *len = at + n;
    return FND_OK;
}

static void path_up(const char *path, uint32_t *len) {
    while (*len > 1u && path[*len - 1u] != '/') --*len;
    if (*len > 1u) --*len;
}

/* ---- fs ---- */

static fnd_status fs_call(uint32_t op, const void *data, uint32_t len, uint32_t a0, uint32_t a1, void *out,
                          uint32_t cap, fnd_msg *rep) {
    uint32_t args[4] = {a0, a1, 0, 0};
    fnd_status st = fnd_call(fnd_fs(), op, args, data, len, out, cap, rep);
    return st < 0 ? st : FND_OK;
}

static fnd_status path_stat(const char *path, uint32_t len, uint8_t *stat) {
    uint8_t got[FND_STAT_BYTES] __attribute__((aligned(4)));
    fnd_status st = fs_call(FND_FS_STAT, path, len, 0, 0, got, sizeof got, 0);
    if (st == FND_OK) copy(stat, got, FND_STAT_BYTES);
    return st;
}

static uint32_t stat_type(const uint8_t *stat) { return rd32(stat); }

/* qid: type u8, 3 pad, generation u32, path u64. fs gives no inode numbers,
 * so the path id is a hash of the path. */
static void put_qid(uint8_t *p, const uint8_t *stat, const char *path, uint32_t len) {
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) hash = (hash ^ (uint8_t)path[i]) * 16777619u;
    p[0] = stat_type(stat) == FND_TYPE_DIR ? QID_DIR : QID_FILE;
    p[1] = p[2] = p[3] = 0;
    wr32(p + 4, rd32(stat + 28) * 1000u + rd32(stat + 32)); /* creation time */
    wr32(p + 8, 0);
    wr32(p + 12, hash);
}

static fnd_status stream_seek(fnd_handle h, uint32_t whence, uint32_t hi, uint32_t lo, fnd_msg *rep) {
    uint32_t args[4] = {whence, hi, lo, 0};
    fnd_status st = fnd_call(h, FND_ST_SEEK, args, 0, 0, 0, 0, rep);
    return st < 0 ? st : FND_OK;
}

static fnd_status stream_open(const char *path, uint32_t len, uint32_t flags, uint32_t mode, fnd_handle *out) {
    fnd_msg rep;
    fnd_status st = fs_call(FND_FS_OPEN, path, len, flags, mode, 0, 0, &rep);
    if (st != FND_OK) return st;
    *out = rep.a3;
    return FND_OK;
}

/* ---- requests: body in, answer body at answer + 4 ---- */

#define OPEN_FLAGS (FND_OPEN_READ | FND_OPEN_WRITE | FND_OPEN_TRUNC | FND_OPEN_APPEND | FND_OPEN_EXEC)

static fnd_status check_open_flags(uint32_t flags) {
    if (flags & ~OPEN_FLAGS) return FND_E_BAD_ARG;
    if (!(flags & (FND_OPEN_READ | FND_OPEN_WRITE | FND_OPEN_EXEC))) return FND_E_BAD_ARG;
    if ((flags & (FND_OPEN_TRUNC | FND_OPEN_APPEND)) && !(flags & FND_OPEN_WRITE)) return FND_E_BAD_ARG;
    return FND_OK;
}

static fnd_status op_hello(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n < 8u || rd16(b + 4) > 64u || n != 8u + rd16(b + 4) || rd16(b + 6)) return FND_E_BAD_ARG;
    if (rd32(b) != 1u) return FND_E_UNSUPPORTED;
    drop_all();
    hello = 1;
    uint8_t *a = answer + 4;
    wr32(a, 1);
    wr32(a + 4, 0);
    wr16(a + 8, FIDS);
    wr16(a + 10, IOUNIT);
    wr32(a + 12, fnd_sys_time_get(0));
    *out = 16;
    return FND_OK;
}

static fnd_status op_attach(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n < 12u || n != 12u + rd16(b + 8) || rd16(b + 10)) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_free_number(rd32(b), 0, &f);
    if (st != FND_OK) return st;
    if (!fnd_name_key_equal(b + 12, rd16(b + 8), (const uint8_t *)"root", 4)) return FND_E_NOT_FOUND;
    if (rd32(b + 4)) return FND_E_ACCESS;
    uint8_t stat[FND_STAT_BYTES];
    if ((st = path_stat("/", 1, stat)) != FND_OK) return st;
    f->state = FID_WALKED;
    f->number = rd32(b);
    f->path[0] = '/';
    f->len = 1;
    put_qid(answer + 4, stat, f->path, f->len);
    wr32(answer + 20, 0);
    *out = 20;
    return FND_OK;
}

static fnd_status op_walk(const uint8_t *b, uint32_t n, uint32_t *out) {
    static char path[PATH_MAX_BYTES];
    if (n < 12u) return FND_E_BAD_ARG;
    uint32_t count = rd16(b + 8), at = 12;
    if (count > WALK_MAX || rd16(b + 10)) return FND_E_BAD_ARG;
    for (uint32_t i = 0; i < count; ++i) { /* the whole message first */
        if (at + 2u > n || at + 2u + rd16(b + at) > n) return FND_E_BAD_ARG;
        at += 2u + rd16(b + at);
    }
    if (at != n) return FND_E_BAD_ARG;
    fid_t *from, *to;
    fnd_status st = fid_get(rd32(b), WALKED, &from);
    if (st != FND_OK) return st;
    uint32_t number = rd32(b + 4);
    if ((st = fid_free_number(number, from, &to)) != FND_OK) return st;
    uint32_t len = from->len, done = 0;
    copy(path, from->path, len);
    at = 12;
    uint8_t stat[FND_STAT_BYTES];
    if ((st = path_stat(path, len, stat)) != FND_OK) return st;
    for (uint32_t i = 0; i < count && st == FND_OK; ++i) {
        const uint8_t *name = b + at + 2u;
        uint32_t k = rd16(b + at);
        at += 2u + k;
        if (stat_type(stat) != FND_TYPE_DIR) st = FND_E_NOT_DIR;
        else if (k == 2u && name[0] == '.' && name[1] == '.') path_up(path, &len);
        else st = path_add(path, &len, name, k);
        if (st == FND_OK) st = path_stat(path, len, stat);
        if (st == FND_OK) put_qid(answer + 12 + 16u * done++, stat, path, len);
        else if (i == 0) return st;
    }
    wr16(answer + 4, done);
    wr16(answer + 6, 0);
    wr32(answer + 8, (uint32_t)st);
    *out = 8u + 16u * done;
    if (st == FND_OK) {
        to->state = FID_WALKED;
        to->number = number;
        to->len = len;
        copy(to->path, path, len);
    }
    return FND_OK;
}

static fnd_status op_clunk(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 4u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), ANY, &f);
    if (st == FND_OK) fid_drop(f);
    *out = 0;
    return st;
}

/* The answer of OPEN and CREATE: qid, iounit, 0. */
static void opened(const uint8_t *stat, const fid_t *f, uint32_t *out) {
    put_qid(answer + 4, stat, f->path, f->len);
    wr16(answer + 20, IOUNIT);
    wr16(answer + 22, 0);
    *out = 20;
}

static fnd_status op_open(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 8u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), WALKED, &f);
    if (st != FND_OK) return st;
    uint32_t flags = rd32(b + 4);
    uint8_t stat[FND_STAT_BYTES];
    if ((st = path_stat(f->path, f->len, stat)) != FND_OK) return st;
    if (stat_type(stat) == FND_TYPE_DIR) {
        if (flags != FND_OPEN_READ) return FND_E_IS_DIR;
        fnd_msg rep;
        if ((st = fs_call(FND_FS_DIR_OPEN, f->path, f->len, 0, 0, 0, 0, &rep)) != FND_OK) return st;
        f->stream = rep.a3;
        f->state = FID_DIR;
    } else {
        if ((st = check_open_flags(flags)) != FND_OK) return st;
        if ((st = stream_open(f->path, f->len, flags, 0, &f->stream)) != FND_OK) return st;
        f->state = FID_FILE;
        f->flags = flags;
        if (flags & FND_OPEN_TRUNC) path_stat(f->path, f->len, stat);
    }
    opened(stat, f, out);
    return FND_OK;
}

static fnd_status op_create(const uint8_t *b, uint32_t n, uint32_t *out) {
    static char path[PATH_MAX_BYTES];
    if (n < 16u || n != 16u + rd16(b + 6) || b[5]) return FND_E_BAD_ARG;
    uint32_t kind = b[4], name_len = rd16(b + 6), flags = rd32(b + 8), mode = rd32(b + 12);
    if (kind != FND_TYPE_FILE && kind != FND_TYPE_DIR) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), WALKED, &f);
    if (st != FND_OK) return st;
    if (kind == FND_TYPE_FILE) st = check_open_flags(flags);
    else st = flags ? FND_E_BAD_ARG : FND_OK;
    if (st != FND_OK) return st;
    uint32_t len = f->len;
    copy(path, f->path, len);
    if (len == 1u && hidden_at_root(b + 16, name_len)) return FND_E_ACCESS;
    if ((st = path_add(path, &len, b + 16, name_len)) != FND_OK) return st;
    if (kind == FND_TYPE_FILE) {
        st = stream_open(path, len, flags | FND_OPEN_CREATE | FND_OPEN_EXCL, mode, &f->stream);
        if (st != FND_OK) return st;
        f->state = FID_FILE;
        f->flags = flags;
    } else {
        if ((st = fs_call(FND_FS_MKDIR, path, len, 0, mode, 0, 0, 0)) != FND_OK) return st;
    }
    copy(f->path, path, len);
    f->len = len;
    uint8_t stat[FND_STAT_BYTES];
    if ((st = path_stat(path, len, stat)) != FND_OK) return st;
    opened(stat, f, out);
    return FND_OK;
}

static fnd_status op_read(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 16u || rd16(b + 14)) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), OPEN_FILE, &f);
    if (st != FND_OK) return st;
    uint32_t count = rd16(b + 12), got = 0;
    if (!count || count > IOUNIT) return FND_E_BAD_ARG;
    if (!(f->flags & (FND_OPEN_READ | FND_OPEN_EXEC))) return FND_E_ACCESS;
    fnd_msg rep;
    if ((st = stream_seek(f->stream, FND_SEEK_SET, rd32(b + 4), rd32(b + 8), &rep)) != FND_OK) return st;
    if ((st = fnd_read(f->stream, answer + 8, count, &got)) != FND_OK) return st;
    wr16(answer + 4, got);
    wr16(answer + 6, 0);
    *out = 4u + got;
    return FND_OK;
}

static fnd_status op_write(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n < 16u || rd16(b + 14) || n != 16u + rd16(b + 12)) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), OPEN_FILE, &f);
    if (st != FND_OK) return st;
    uint32_t count = rd16(b + 12), put = 0;
    if (!count || count > IOUNIT) return FND_E_BAD_ARG;
    if (!(f->flags & FND_OPEN_WRITE)) return FND_E_ACCESS;
    fnd_msg rep;
    if (!(f->flags & FND_OPEN_APPEND) &&
        (st = stream_seek(f->stream, FND_SEEK_SET, rd32(b + 4), rd32(b + 8), &rep)) != FND_OK)
        return st;
    if ((st = fnd_write(f->stream, b + 16, count, &put)) != FND_OK) return st;
    if ((st = stream_seek(f->stream, FND_SEEK_CUR, 0, 0, &rep)) != FND_OK) return st;
    wr16(answer + 4, put);
    wr16(answer + 6, 0);
    wr32(answer + 8, rep.a0);
    wr32(answer + 12, rep.a1);
    *out = 12;
    return FND_OK;
}

/* The next record of f's listing that the host may see, at listing + dc.pos.
 * 0 at the end. */
static fnd_status entry_peek(const fid_t *f, const uint8_t **record) {
    for (;;) {
        if (dc.pos == dc.used) {
            fnd_msg rep;
            fnd_status st = fnd_call(f->stream, FND_DIR_NEXT, 0, 0, 0, listing, sizeof listing, &rep);
            if (st != FND_OK) return st < 0 ? st : FND_E_IO;
            if (rep.len > sizeof listing) return FND_E_FORMAT;
            dc.pos = 0;
            dc.used = rep.len;
            if (!rep.len) {
                *record = 0;
                return FND_OK;
            }
        }
        const uint8_t *r = listing + dc.pos;
        uint32_t left = dc.used - dc.pos;
        if (left < FND_DIRENT_HEAD || rd32(r) < FND_DIRENT_HEAD || (rd32(r) & 3u) || rd32(r) > left ||
            rd16(r + 68) > rd32(r) - FND_DIRENT_HEAD)
            return FND_E_FORMAT;
        if (rd16(r + 68) > NAME_WIRE_MAX || (f->len == 1u && hidden_at_root(r + FND_DIRENT_HEAD, rd16(r + 68)))) {
            dc.pos += rd32(r);
            continue;
        }
        *record = r;
        return FND_OK;
    }
}

static fnd_status op_readdir(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 12u || rd16(b + 10)) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), OPEN_DIR, &f);
    if (st != FND_OK) return st;
    uint32_t cookie = rd32(b + 4), limit = rd16(b + 8);
    if (limit < 76u || limit > BODY_MAX) return FND_E_BAD_ARG;
    if (dc.owner != f || cookie < dc.index) {
        st = fnd_call(f->stream, FND_DIR_REWIND, 0, 0, 0, 0, 0, 0);
        if (st < 0) return st;
        dc.owner = f;
        dc.used = dc.pos = dc.index = 0;
    }
    const uint8_t *r;
    while (dc.index < cookie) {
        if ((st = entry_peek(f, &r)) != FND_OK) return st;
        if (!r) return FND_E_BAD_ARG; /* unknown cookie */
        dc.pos += rd32(r);
        ++dc.index;
    }
    uint32_t used = 8, count = 0;
    for (;;) {
        if ((st = entry_peek(f, &r)) != FND_OK) return st;
        if (!r) break;
        /* the fs record without its length: stat, name lengths, name */
        uint32_t bytes = 68u + rd16(r + 68), size = (bytes + 3u) & ~3u;
        if (used + size > limit) {
            if (!count) return FND_E_LIMIT;
            break;
        }
        copy(answer + 4 + used, r + 4, bytes);
        for (uint32_t i = bytes; i < size; ++i) answer[4u + used + i] = 0;
        used += size;
        ++count;
        dc.pos += rd32(r);
        ++dc.index;
    }
    wr32(answer + 4, dc.index);
    wr16(answer + 8, count);
    wr16(answer + 10, 0);
    *out = used;
    return FND_OK;
}

static fnd_status op_stat(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 4u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), ANY, &f);
    if (st != FND_OK) return st;
    uint8_t *stat = answer + 20;
    if (f->state == FID_FILE) {
        fnd_stat_t got;
        if ((st = fnd_stream_stat(f->stream, &got)) != FND_OK) return st;
        copy(stat, &got, FND_STAT_BYTES);
    } else if ((st = path_stat(f->path, f->len, stat)) != FND_OK) {
        return st;
    }
    put_qid(answer + 4, stat, f->path, f->len);
    *out = 16u + FND_STAT_BYTES;
    return FND_OK;
}

static fnd_status op_setattr(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 36u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), WALKED | OPEN_FILE, &f);
    if (st != FND_OK) return st;
    uint32_t mask = rd32(b + 4);
    if (!mask || mask > 15u) return FND_E_BAD_ARG;
    if (mask & SET_MTIME) return FND_E_UNSUPPORTED; /* fs has no operation for it */
    if (mask & SET_SIZE) {
        if (f->state != FID_FILE || !(f->flags & FND_OPEN_WRITE)) return FND_E_ACCESS;
        uint32_t args[4] = {0, rd32(b + 16), rd32(b + 20), 0};
        st = fnd_call(f->stream, FND_ST_TRUNCATE, args, 0, 0, 0, 0, 0);
        if (st < 0) return st;
    }
    if ((mask & SET_MODE) && (st = fs_call(FND_FS_CHMOD, f->path, f->len, rd32(b + 8), 0, 0, 0, 0)) != FND_OK)
        return st;
    if ((mask & SET_UID) && (st = fs_call(FND_FS_CHOWN, f->path, f->len, rd32(b + 12), 0, 0, 0, 0)) != FND_OK)
        return st;
    *out = 0;
    return FND_OK;
}

static fnd_status op_remove(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 8u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), ANY, &f);
    if (st != FND_OK) return st;
    uint32_t flags = rd32(b + 4);
    if (flags > 1u || f->state != FID_WALKED) st = FND_E_BAD_ARG;
    else if (f->len == 1u) st = FND_E_ACCESS;
    else st = fs_call(flags ? FND_FS_RMDIR : FND_FS_UNLINK, f->path, f->len, 0, 0, 0, 0, 0);
    fid_drop(f); /* whatever happened (CFP REMOVE) */
    *out = 0;
    return st;
}

static fnd_status op_rename(const uint8_t *b, uint32_t n, uint32_t *out) {
    static char both[2u * PATH_MAX_BYTES];
    if (n < 12u) return FND_E_BAD_ARG;
    uint32_t old_len = rd16(b + 8), new_len = rd16(b + 10);
    if (n != 12u + old_len + new_len) return FND_E_BAD_ARG;
    fid_t *from, *to;
    fnd_status st = fid_get(rd32(b), WALKED, &from);
    if (st == FND_OK) st = fid_get(rd32(b + 4), WALKED, &to);
    if (st != FND_OK) return st;
    if (to->len == 1u && hidden_at_root(b + 12 + old_len, new_len)) return FND_E_ACCESS;
    uint32_t a = from->len;
    copy(both, from->path, a);
    if ((st = path_add(both, &a, b + 12, old_len)) != FND_OK) return st;
    char *second = both + a;
    uint32_t c = to->len;
    copy(second, to->path, c);
    if ((st = path_add(second, &c, b + 12 + old_len, new_len)) != FND_OK) return st;
    *out = 0;
    return fs_call(FND_FS_RENAME, both, a + c, a, 0, 0, 0, 0);
}

static fnd_status op_sync(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 4u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), ANY, &f);
    if (st != FND_OK) return st;
    *out = 0;
    if (f->state == FID_FILE) return fnd_sync(f->stream);
    return fs_call(FND_FS_SYNC, f->path, f->len, 0, 0, 0, 0, 0);
}

static fnd_status op_statfs(const uint8_t *b, uint32_t n, uint32_t *out) {
    if (n != 4u) return FND_E_BAD_ARG;
    fid_t *f;
    fnd_status st = fid_get(rd32(b), ANY, &f);
    if (st != FND_OK) return st;
    uint8_t info[FND_VOLINFO_BYTES] __attribute__((aligned(4)));
    if ((st = fs_call(FND_FS_VOLUME_INFO, f->path, f->len, 0, 0, info, sizeof info, 0)) != FND_OK) return st;
    copy(answer + 4, info, sizeof info);
    *out = sizeof info;
    return FND_OK;
}

/* One request of n bytes in `request`; returns the answer's size. */
static uint32_t serve(uint32_t n) {
    uint32_t type = n ? request[0] : 0, body = 0;
    const uint8_t *b = request + 4;
    fnd_status st;
    if (n < 4u || request[1] || request[2] || request[3] || n - 4u > BODY_MAX) {
        st = FND_E_BAD_ARG;
    } else if (type == T_HELLO) {
        st = op_hello(b, n - 4u, &body);
    } else if (!hello) {
        st = FND_E_BAD_ARG;
    } else {
        n -= 4u;
        switch (type) {
        case T_ATTACH: st = op_attach(b, n, &body); break;
        case T_WALK: st = op_walk(b, n, &body); break;
        case T_CLUNK: st = op_clunk(b, n, &body); break;
        case T_OPEN: st = op_open(b, n, &body); break;
        case T_CREATE: st = op_create(b, n, &body); break;
        case T_READ: st = op_read(b, n, &body); break;
        case T_WRITE: st = op_write(b, n, &body); break;
        case T_READDIR: st = op_readdir(b, n, &body); break;
        case T_STAT: st = op_stat(b, n, &body); break;
        case T_SETATTR: st = op_setattr(b, n, &body); break;
        case T_REMOVE: st = op_remove(b, n, &body); break;
        case T_RENAME: st = op_rename(b, n, &body); break;
        case T_SYNC: st = op_sync(b, n, &body); break;
        case T_STATFS: st = op_statfs(b, n, &body); break;
        default: st = FND_E_UNSUPPORTED; break;
        }
    }
    answer[1] = answer[2] = answer[3] = 0;
    if (st != FND_OK) {
        answer[0] = R_ERROR;
        wr32(answer + 4, (uint32_t)st);
        wr16(answer + 8, 0); /* no message */
        wr16(answer + 10, 0);
        return 12;
    }
    answer[0] = (uint8_t)(type | 0x80u);
    return 4u + body;
}

int main(void) {
    fnd_init();
    int32_t service;
    while ((service = fnd_sys_svc_lookup("dev.slinkfs")) <= 0) fnd_sys_sleep(1);
    uint32_t args[4] = {FND_OPEN_READ | FND_OPEN_WRITE, 0, 0, 0};
    fnd_msg rep;
    /* No SLINK on this machine: nothing to serve. */
    if (fnd_call((fnd_handle)service, FND_DEV_OPEN, args, 0, 0, 0, 0, &rep) < 0) fnd_exit(0);
    fnd_handle link = rep.a3;
    fnd_sys_handle_close((fnd_handle)service);
    while (!fnd_fs()) fnd_sys_sleep(1);
    for (;;) {
        uint32_t want[4] = {sizeof request, 0, 0, 0};
        fnd_status st = fnd_call(link, FND_ST_READ, want, 0, 0, request, sizeof request, &rep);
        if (st != FND_OK) {
            fnd_sys_sleep(10);
            continue;
        }
        if (rep.a0 == 1u && !rep.len) { /* the host is gone */
            drop_all();
            continue;
        }
        uint32_t len = serve(rep.len);
        for (uint32_t tries = 0; tries < 500u; ++tries) {
            if (fnd_call(link, FND_ST_WRITE, 0, answer, len, 0, 0, 0) != FND_E_WOULD_BLOCK) break;
            fnd_sys_sleep(1);
        }
    }
}
