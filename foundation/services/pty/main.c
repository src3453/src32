/* The pty service (doc/spec_Foundation_API.md §9.10): pseudo-terminals.
 *
 * It registers as "dev.pty". fs binds /dev/ptmx and /dev/pty0../dev/pty7 to it and tells the nodes apart by
 * DEV_OPEN a1 (0 = ptmx, n + 1 = pty<n>). Opening ptmx makes a master and takes a free pair; opening pty<n>
 * makes a slave of a pair whose master is open. A stream is a channel of the service's port whose badge names
 * it, like the pipe and console services.
 *
 * The slave speaks the console protocol (§8): LINE and RAW reads, CON_READ_KEY, CON_BREAK_WAIT, CON_GET_SIZE,
 * CON_CLEAR and so on, so a program that runs on the console runs on a pty. What the master writes is a
 * terminal's input (UTF-8 and the xterm key sequences of §8, decoded here into keys); what the slave writes
 * (and what LINE mode echoes) is the terminal's output, a UTF-8 and ANSI byte stream (§8.1.1) that the master
 * reads. Output waits in a ring while the master is slow and a slave write waits for room (atomic, like a
 * pipe); keys that nobody reads are dropped when the queue is full, like the console's UART input. */
#include <foundation/fnd.h>
#include <foundation/sys.h>

#define PTYS FND_PTY_COUNT
#define STREAMS 32u
#define PENDING 16u
#define KEYS 256u
#define RING_SIZE (2u * FND_IPC_MAX_DATA) /* the largest write fits even with every LF doubled */
#define ANSWERED 0x7FFFFFFF               /* master_op/slave_op: the reply was sent or comes later */
#define LINE_MAX 1023u
#define ESC_TICKS 5u
#define POLL_TICKS 1u
#define LOOKUP_BADGE 0x80000000u
#define DEFAULT_COLS 80u
#define DEFAULT_ROWS 24u
#define SIZE_MAX_DIM 1000u

enum { KIND_MASTER = 1, KIND_SLAVE = 2 };

struct stream {
    uint32_t badge; /* 0: free */
    uint32_t kind, pty, flags;
};

/* Key decoding of the master's input bytes (the same rules as the console's UART, §8). */
struct decoder {
    uint32_t utf, minimum, left, escape, parameter, modifier, deadline;
    int after_cr;
};

struct pty {
    uint32_t used;
    uint32_t master_open;   /* the master stream exists */
    uint32_t slave_streams; /* open slave streams */
    uint32_t slave_seen;    /* a slave was opened at least once (the master sees EOF after the last one closes) */
    uint32_t cols, rows, flags, mode;
    struct decoder dec;
    fnd_key_t keys[KEYS];
    uint32_t key_head, key_count;
    char edit[LINE_MAX + 1u];
    uint32_t edit_len;
    char ready[LINE_MAX + 1u];
    uint32_t ready_len, ready_pos;
    int ready_eof;
    uint32_t break_token, break_badge;
    uint8_t ring[RING_SIZE];
    uint32_t ring_head, ring_count;
    int out_cr; /* the last byte written was CR (no LF doubling after it) */
};

struct pending {
    uint32_t token, badge; /* badge 0: free */
    uint32_t seq;
    uint32_t op;  /* FND_ST_READ or FND_CON_READ_KEY (slave), FND_ST_READ or FND_ST_WRITE (master read, slave write) */
    uint32_t kind, pty;
    uint32_t max; /* reads: bytes asked for; slave ST_WRITE: bytes in wbuf */
    uint8_t wbuf[FND_IPC_MAX_DATA];
};

static struct stream streams[STREAMS];
static struct pty ptys[PTYS];
static struct pending pending[PENDING];
static uint32_t next_badge, next_seq;
static uint8_t data[FND_IPC_MAX_DATA];
static uint8_t out[FND_IPC_MAX_DATA];

static int32_t reply(uint32_t token, int32_t result, uint32_t a0, uint32_t a1, uint32_t a2, const void *buf,
                     uint32_t len) {
    fnd_msg msg = {(uint32_t)result, 0, a0, a1, a2, 0, (uint32_t)(uintptr_t)buf, len};
    return fnd_sys_ipc_reply(token, &msg); /* a client that is gone needs no answer */
}

static struct stream *find_stream(uint32_t badge) {
    for (uint32_t i = 0; badge && i < STREAMS; ++i) {
        if (streams[i].badge == badge)
            return &streams[i];
    }
    return 0;
}

/* ---- terminal output: slave -> master ---- */

static uint32_t out_free(const struct pty *p) { return RING_SIZE - p->ring_count; }

/* The bytes that writing text takes in the ring: every LF not after a CR becomes CR LF when ONLCR is on. */
static uint32_t out_need(const struct pty *p, const uint8_t *text, uint32_t len) {
    uint32_t n = len;
    int cr = p->out_cr;
    for (uint32_t i = 0; (p->flags & FND_PTY_F_ONLCR) && i < len; ++i) {
        if (text[i] == '\n' && !cr)
            ++n;
        cr = text[i] == '\r';
    }
    return n;
}

static void ring_put(struct pty *p, uint8_t b) {
    p->ring[(p->ring_head + p->ring_count) % RING_SIZE] = b;
    ++p->ring_count;
}

/* The caller has checked out_need <= out_free. */
static void out_emit(struct pty *p, const uint8_t *text, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t b = text[i];
        if (b == '\n' && !p->out_cr && (p->flags & FND_PTY_F_ONLCR))
            ring_put(p, '\r');
        ring_put(p, b);
        p->out_cr = b == '\r';
    }
}

/* Output of the service itself (echo, CON_CLEAR and friends): dropped when the ring is full, because
 * nothing may wait here. */
static void out_try(struct pty *p, const void *text, uint32_t len) {
    if (!p->master_open || out_need(p, text, len) > out_free(p))
        return;
    out_emit(p, text, len);
}

static uint32_t put_number(uint8_t *buf, uint32_t n) {
    uint8_t digits[10];
    uint32_t len = 0, k = 0;
    do {
        digits[len++] = (uint8_t)('0' + n % 10u);
        n /= 10u;
    } while (n);
    while (len)
        buf[k++] = digits[--len];
    return k;
}

/* ---- pending requests ---- */

static struct pending *queue(const fnd_recv *r, uint32_t op, uint32_t kind, uint32_t pty, uint32_t max) {
    for (uint32_t i = 0; i < PENDING; ++i) {
        struct pending *q = &pending[i];
        if (q->badge)
            continue;
        q->token = r->token;
        q->badge = r->badge;
        q->seq = ++next_seq;
        q->op = op;
        q->kind = kind;
        q->pty = pty;
        q->max = max;
        return q;
    }
    return 0;
}

/* Master reads and slave writes of a pair that its state now settles. */
static void settle(struct pty *p, uint32_t index) {
    for (int progress = 1; progress;) {
        progress = 0;
        for (uint32_t i = 0; i < PENDING; ++i) {
            struct pending *q = &pending[i];
            if (!q->badge || q->pty != index)
                continue;
            if (q->kind == KIND_MASTER && q->op == FND_ST_READ) {
                if (p->ring_count) {
                    uint32_t n = p->ring_count < q->max ? p->ring_count : q->max;
                    for (uint32_t k = 0; k < n; ++k)
                        out[k] = p->ring[(p->ring_head + k) % RING_SIZE];
                    p->ring_head = (p->ring_head + n) % RING_SIZE;
                    p->ring_count -= n;
                    reply(q->token, FND_OK, 0, 0, 0, out, n);
                    q->badge = 0;
                    progress = 1;
                } else if (p->slave_seen && !p->slave_streams) { /* the slave side is closed: EOF */
                    reply(q->token, FND_OK, 0, 0, 0, 0, 0);
                    q->badge = 0;
                    progress = 1;
                }
            } else if (q->kind == KIND_SLAVE && q->op == FND_ST_WRITE) {
                if (!p->master_open) {
                    reply(q->token, FND_E_PEER_GONE, 0, 0, 0, 0, 0);
                    q->badge = 0;
                    progress = 1;
                } else if (out_need(p, q->wbuf, q->max) <= out_free(p)) {
                    out_emit(p, q->wbuf, q->max);
                    reply(q->token, FND_OK, q->max, 0, 0, 0, 0);
                    q->badge = 0;
                    progress = 1;
                }
            }
        }
    }
}

/* ---- terminal input: master -> slave ---- */

static uint32_t encode(uint32_t cp, char *buf) {
    if (cp < 0x80u) {
        buf[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        buf[0] = (char)(0xC0u | cp >> 6);
        buf[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        buf[0] = (char)(0xE0u | cp >> 12);
        buf[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    buf[0] = (char)(0xF0u | cp >> 18);
    buf[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    buf[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    buf[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* One input byte; returns 1 with *key set when it completes a key. */
static int dec_byte(struct decoder *d, uint8_t b, uint32_t now, fnd_key_t *key) {
    *key = (fnd_key_t){0};
    if (d->escape) {
        uint32_t old = d->escape;
        d->escape = 0;
        if (old == 1 && (b == '[' || b == 'O')) {
            d->escape = 2;
            d->parameter = d->modifier = 0;
            return 0;
        }
        if (old == 2 || old == 4) {
            /* 2: the key number; 4: the xterm modifier after ';' (1 + Shift 1, Alt 2, Ctrl 4). */
            if (b >= '0' && b <= '9') {
                uint32_t *value = old == 2 ? &d->parameter : &d->modifier;
                *value = *value < 100 ? *value * 10 + b - '0' : 100;
                d->escape = old;
                return 0;
            }
            if (b == ';' && old == 2) {
                d->escape = 4;
                return 0;
            }
            if (d->modifier > 8) {
                if (b < 0x40 || b > 0x7e)
                    d->escape = 3;
                return 0;
            }
            switch (b) {
            case 'A': key->code = FND_KEY_UP; break;
            case 'B': key->code = FND_KEY_DOWN; break;
            case 'C': key->code = FND_KEY_RIGHT; break;
            case 'D': key->code = FND_KEY_LEFT; break;
            case 'H': key->code = FND_KEY_HOME; break;
            case 'F': key->code = FND_KEY_END; break;
            case 'Z': key->code = FND_KEY_TAB; key->mods = FND_MOD_SHIFT; break;
            case '~':
                if (d->parameter == 1 || d->parameter == 7) key->code = FND_KEY_HOME;
                if (d->parameter == 4 || d->parameter == 8) key->code = FND_KEY_END;
                if (d->parameter == 3) key->code = FND_KEY_DELETE;
                if (d->parameter == 5) key->code = FND_KEY_PAGE_UP;
                if (d->parameter == 6) key->code = FND_KEY_PAGE_DOWN;
                break;
            default:
                if (b < 0x40 || b > 0x7e)
                    d->escape = 3; /* an intermediate byte: discard through the final byte */
                break;
            }
            if (!key->code)
                return 0;
            if (d->modifier) {
                uint32_t bits = d->modifier - 1;
                if (bits & 1) key->mods |= FND_MOD_SHIFT;
                if (bits & 2) key->mods |= FND_MOD_ALT;
                if (bits & 4) key->mods |= FND_MOD_CTRL;
            }
            return 1;
        }
        if (old == 3) {
            if (b < 0x40 || b > 0x7e)
                d->escape = 3;
            return 0;
        }
        key->mods = FND_MOD_ALT; /* ESC plus an ordinary character: the character with Alt */
    }
    if (d->left) {
        if ((b & 0xc0) == 0x80) {
            d->utf = (d->utf << 6) | (b & 63);
            if (--d->left)
                return 0;
            key->code = FND_KEY_CHAR;
            key->ch = d->utf < d->minimum || d->utf > 0x10ffff || (d->utf >= 0xd800 && d->utf <= 0xdfff) ? 0xfffd : d->utf;
            return 1;
        }
        d->left = 0; /* resynchronize on the new byte */
    }
    if (b == '\n' && d->after_cr) {
        d->after_cr = 0;
        return 0;
    }
    d->after_cr = b == '\r';
    if (b == '\r' || b == '\n') key->code = FND_KEY_ENTER;
    else if (b == 8 || b == 127) key->code = FND_KEY_BACKSPACE;
    else if (b == 9) key->code = FND_KEY_TAB;
    else if (b == 27) {
        d->escape = 1;
        d->deadline = now + ESC_TICKS;
        return 0;
    } else if (b < 32) {
        key->code = FND_KEY_CHAR;
        key->ch = !b ? ' ' : b <= 26 ? 'a' + b - 1 : '@' + b;
        key->mods |= FND_MOD_CTRL;
    } else if (b < 128) {
        key->code = FND_KEY_CHAR;
        key->ch = b;
    } else if (b >= 0xc2 && b <= 0xf4) {
        d->left = b < 0xe0 ? 1 : b < 0xf0 ? 2 : 3;
        d->minimum = d->left == 1 ? 0x80 : d->left == 2 ? 0x800 : 0x10000;
        d->utf = b & (d->left == 1 ? 31 : d->left == 2 ? 15 : 7);
        return 0;
    } else {
        key->code = FND_KEY_CHAR;
        key->ch = 0xfffd;
    }
    return 1;
}

static void drop_pending(struct pending *q) { q->badge = 0; }

/* The oldest waiting read of the slave side (ST_READ or CON_READ_KEY). */
static struct pending *oldest_reader(uint32_t index) {
    struct pending *best = 0;
    for (uint32_t i = 0; i < PENDING; ++i) {
        struct pending *q = &pending[i];
        if (!q->badge || q->pty != index || q->kind != KIND_SLAVE || (q->op != FND_ST_READ && q->op != FND_CON_READ_KEY))
            continue;
        if (!best || (int32_t)(q->seq - best->seq) < 0)
            best = q;
    }
    return best;
}

/* Answers the oldest ST_READ from the finished line. */
static int serve_ready(struct pty *p, uint32_t index) {
    struct pending *q = oldest_reader(index);
    if (!q || q->op != FND_ST_READ || !(p->ready_len || p->ready_eof))
        return 0;
    uint32_t n = p->ready_len - p->ready_pos;
    if (n > q->max)
        n = q->max;
    reply(q->token, FND_OK, 0, 0, 0, p->ready + p->ready_pos, n);
    p->ready_pos += n;
    if (p->ready_pos == p->ready_len) {
        p->ready_len = p->ready_pos = 0;
        p->ready_eof = 0;
    }
    drop_pending(q);
    return 1;
}

/* LINE mode editing (§8.2): characters at the end and Backspace, echoed; Enter finishes the line with LF;
 * Ctrl+D on an empty line is EOF. */
static void line_key(struct pty *p, const fnd_key_t *k) {
    if (k->code == FND_KEY_ENTER) {
        p->edit[p->edit_len++] = '\n';
        for (uint32_t i = 0; i < p->edit_len; ++i)
            p->ready[i] = p->edit[i];
        p->ready_len = p->edit_len;
        p->ready_pos = 0;
        p->edit_len = 0;
        out_try(p, "\n", 1);
    } else if (k->code == FND_KEY_BACKSPACE) {
        if (p->edit_len) {
            do
                --p->edit_len;
            while (p->edit_len && ((uint8_t)p->edit[p->edit_len] & 0xC0u) == 0x80u);
            out_try(p, "\b \b", 3);
        }
    } else if (k->code == FND_KEY_CHAR && (k->mods & FND_MOD_CTRL)) {
        if (k->ch == 'd' && p->edit_len == 0)
            p->ready_eof = 1;
        else if (k->ch == 'c')
            p->edit_len = 0; /* §8.4 without a break waiter: drop the line */
    } else if (k->code == FND_KEY_CHAR) {
        char buf[4];
        uint32_t n = encode(k->ch, buf);
        if (p->edit_len + n < LINE_MAX) {
            for (uint32_t i = 0; i < n; ++i)
                p->edit[p->edit_len++] = buf[i];
            out_try(p, buf, n);
        }
    }
}

static void unget_key(struct pty *p, const fnd_key_t *k) {
    p->key_head = (p->key_head + KEYS - 1u) % KEYS;
    p->keys[p->key_head] = *k;
    ++p->key_count;
}

/* Gives queued keys to the waiting slave reads, oldest first. */
static void dispatch(struct pty *p, uint32_t index) {
    for (;;) {
        if (serve_ready(p, index))
            continue;
        struct pending *q = oldest_reader(index);
        if (!q || !p->key_count)
            return;
        fnd_key_t k = p->keys[p->key_head];
        p->key_head = (p->key_head + 1u) % KEYS;
        --p->key_count;
        if (q->op == FND_CON_READ_KEY) {
            if (reply(q->token, FND_OK, k.code, k.ch, k.mods, 0, 0) != FND_OK)
                unget_key(p, &k); /* the reader was killed before CLIENT_GONE reached us */
            drop_pending(q);
        } else if (p->mode != FND_CON_LINE) {
            char buf[4];
            if (k.code == FND_KEY_CHAR && !(k.mods & FND_MOD_CTRL)) {
                if (reply(q->token, FND_OK, 0, 0, 0, buf, encode(k.ch, buf)) != FND_OK)
                    unget_key(p, &k);
                drop_pending(q);
            }
        } else {
            line_key(p, &k);
        }
    }
}

/* §8.4: with a break waiter, Ctrl+C answers it, fails every pending read and drops the line; it never
 * reaches the queue. */
static void take_break(struct pty *p, uint32_t index) {
    reply(p->break_token, FND_OK, 0, 0, 0, 0, 0);
    p->break_token = 0;
    for (uint32_t i = 0; i < PENDING; ++i) {
        struct pending *q = &pending[i];
        if (q->badge && q->pty == index && q->kind == KIND_SLAVE && (q->op == FND_ST_READ || q->op == FND_CON_READ_KEY)) {
            reply(q->token, FND_E_INTERRUPTED, 0, 0, 0, 0, 0);
            q->badge = 0;
        }
    }
    p->edit_len = 0;
    p->key_count = 0;
}

static void accept_key(struct pty *p, uint32_t index, const fnd_key_t *k) {
    if (p->break_token && p->mode != FND_CON_RAW_NOBREAK && k->code == FND_KEY_CHAR && k->ch == 'c' &&
        (k->mods & FND_MOD_CTRL)) {
        take_break(p, index);
        return;
    }
    if (p->key_count < KEYS) {
        p->keys[(p->key_head + p->key_count) % KEYS] = *k;
        ++p->key_count;
    }
}

static void feed(struct pty *p, uint32_t index, const uint8_t *bytes, uint32_t len) {
    uint32_t now = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    fnd_key_t k;
    for (uint32_t i = 0; i < len; ++i) {
        if (dec_byte(&p->dec, bytes[i], now, &k))
            accept_key(p, index, &k);
    }
    dispatch(p, index);
}

/* A lone ESC is a key once nothing follows it for ESC_TICKS; an unfinished sequence is dropped. */
static int poll_escapes(void) {
    uint32_t now = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    int waiting = 0;
    for (uint32_t i = 0; i < PTYS; ++i) {
        struct pty *p = &ptys[i];
        if (!p->used || !p->dec.escape)
            continue;
        if ((int32_t)(now - p->dec.deadline) < 0) {
            waiting = 1;
            continue;
        }
        uint32_t old = p->dec.escape;
        p->dec.escape = 0;
        if (old == 1) {
            fnd_key_t k = {0};
            k.code = FND_KEY_ESC;
            accept_key(p, i, &k);
            dispatch(p, i);
        }
    }
    return waiting;
}

/* ---- lifetime ---- */

/* The master is gone: reads of the slave end, writes fail (hangup). */
static void hangup(struct pty *p, uint32_t index) {
    for (uint32_t i = 0; i < PENDING; ++i) {
        struct pending *q = &pending[i];
        if (!q->badge || q->pty != index || q->kind != KIND_SLAVE)
            continue;
        if (q->op == FND_ST_READ)
            reply(q->token, FND_OK, 0, 0, 0, 0, 0);
        else
            reply(q->token, FND_E_PEER_GONE, 0, 0, 0, 0, 0);
        q->badge = 0;
    }
    if (p->break_token) {
        reply(p->break_token, FND_E_PEER_GONE, 0, 0, 0, 0, 0);
        p->break_token = 0;
    }
    settle(p, index);
}

static void release_if_free(struct pty *p) {
    if (p->used && !p->master_open && !p->slave_streams)
        p->used = 0;
}

static void init_pty(struct pty *p) {
    *p = (struct pty){0};
    p->used = 1;
    p->master_open = 1;
    p->cols = DEFAULT_COLS;
    p->rows = DEFAULT_ROWS;
    p->flags = FND_PTY_F_ONLCR;
    p->mode = FND_CON_LINE;
}

/* ---- requests ---- */

static int32_t dev_open(fnd_handle port, uint32_t token, uint32_t flags, uint32_t unit) {
    if (!flags || (flags & ~(FND_OPEN_READ | FND_OPEN_WRITE)))
        return FND_E_BAD_ARG;
    if (unit > PTYS)
        return FND_E_BAD_ARG;
    uint32_t index = 0;
    if (unit == 0) {
        for (; index < PTYS && ptys[index].used; ++index) {
        }
        if (index == PTYS)
            return FND_E_LIMIT;
    } else {
        index = unit - 1u;
        if (!ptys[index].used || !ptys[index].master_open)
            return FND_E_NO_MEDIA;
    }
    for (uint32_t i = 0; i < STREAMS; ++i) {
        if (streams[i].badge)
            continue;
        /* §4.4: a badge is not reused right after it is freed. */
        next_badge = next_badge >= 0x7FFFFFFFu ? 1u : next_badge + 1u;
        int32_t ch = fnd_sys_chan_create(port, next_badge);
        if (ch < 0)
            return ch;
        fnd_msg msg = {FND_OK, FND_MSG_XFER_HANDLE, 0, 0, 0, (uint32_t)ch, 0, 0};
        if (fnd_sys_ipc_reply(token, &msg) != FND_OK) {
            fnd_sys_handle_close((uint32_t)ch);
            return FND_OK; /* the client is gone: nothing changes */
        }
        streams[i].badge = next_badge;
        streams[i].flags = flags;
        streams[i].pty = index;
        if (unit == 0) {
            init_pty(&ptys[index]);
            streams[i].kind = KIND_MASTER;
        } else {
            streams[i].kind = KIND_SLAVE;
            ++ptys[index].slave_streams;
            ptys[index].slave_seen = 1;
        }
        return FND_OK; /* answered */
    }
    return FND_E_LIMIT;
}

static int32_t master_op(struct stream *s, const fnd_recv *r, uint32_t a[3]) {
    const fnd_msg *m = &r->msg;
    struct pty *p = &ptys[s->pty];
    switch (m->op) {
    case FND_ST_READ:
        if (!(s->flags & FND_OPEN_READ))
            return FND_E_ACCESS;
        if (m->a0 == 0 || m->a0 > FND_IPC_MAX_DATA)
            return FND_E_BAD_ARG;
        if (!queue(r, FND_ST_READ, KIND_MASTER, s->pty, m->a0 < r->reply_cap ? m->a0 : r->reply_cap))
            return FND_E_LIMIT;
        settle(p, s->pty);
        return ANSWERED; /* now or later */
    case FND_ST_WRITE:
        if (!(s->flags & FND_OPEN_WRITE))
            return FND_E_ACCESS;
        feed(p, s->pty, data, m->len);
        a[0] = m->len;
        return FND_OK;
    case FND_ST_STAT: {
        fnd_stat_t st = {FND_TYPE_DEVICE};
        for (uint32_t i = 0; i < sizeof st; ++i)
            out[i] = ((const uint8_t *)&st)[i];
        reply(r->token, FND_OK, 0, 0, 0, out, sizeof st);
        return ANSWERED;
    }
    case FND_ST_SYNC:
        return FND_OK;
    case FND_PTY_GET_INFO:
        a[0] = s->pty;
        return FND_OK;
    case FND_PTY_SET_SIZE:
        if (!m->a0 || !m->a1 || m->a0 > SIZE_MAX_DIM || m->a1 > SIZE_MAX_DIM)
            return FND_E_BAD_ARG;
        p->cols = m->a0;
        p->rows = m->a1;
        return FND_OK;
    case FND_PTY_GET_SIZE:
        a[0] = p->cols;
        a[1] = p->rows;
        return FND_OK;
    case FND_PTY_SET_FLAGS:
        if (m->a0 & ~FND_PTY_F_ONLCR)
            return FND_E_BAD_ARG;
        a[0] = p->flags;
        p->flags = m->a0;
        return FND_OK;
    default:
        return FND_E_UNSUPPORTED;
    }
}

static int32_t slave_op(struct stream *s, const fnd_recv *r, uint32_t a[3]) {
    const fnd_msg *m = &r->msg;
    struct pty *p = &ptys[s->pty];
    uint8_t esc[32];
    switch (m->op) {
    case FND_ST_READ:
        if (!(s->flags & FND_OPEN_READ))
            return FND_E_ACCESS;
        if (m->a0 == 0 || m->a0 > FND_IPC_MAX_DATA)
            return FND_E_BAD_ARG;
        if (!queue(r, FND_ST_READ, KIND_SLAVE, s->pty, m->a0 < r->reply_cap ? m->a0 : r->reply_cap))
            return FND_E_LIMIT;
        dispatch(p, s->pty);
        if (!p->master_open)
            hangup(p, s->pty);
        return ANSWERED;
    case FND_CON_READ_KEY:
        if (!(s->flags & FND_OPEN_READ))
            return FND_E_ACCESS;
        if (!(m->a0 & FND_CON_NOWAIT)) {
            if (!queue(r, FND_CON_READ_KEY, KIND_SLAVE, s->pty, 0))
                return FND_E_LIMIT;
            dispatch(p, s->pty);
            if (!p->master_open)
                hangup(p, s->pty);
            return ANSWERED;
        }
        /* A queued key now, if no earlier request waits for it; else END. */
        if (oldest_reader(s->pty) || !p->key_count)
            return FND_END;
        a[0] = p->keys[p->key_head].code;
        a[1] = p->keys[p->key_head].ch;
        a[2] = p->keys[p->key_head].mods;
        p->key_head = (p->key_head + 1u) % KEYS;
        --p->key_count;
        return FND_OK;
    case FND_ST_WRITE:
        if (!(s->flags & FND_OPEN_WRITE))
            return FND_E_ACCESS;
        if (!p->master_open)
            return FND_E_PEER_GONE;
        if (m->len > FND_IPC_MAX_DATA)
            return FND_E_BAD_ARG;
        if (out_need(p, data, m->len) <= out_free(p)) {
            out_emit(p, data, m->len);
            a[0] = m->len;
            return FND_OK;
        }
        {
            struct pending *q = queue(r, FND_ST_WRITE, KIND_SLAVE, s->pty, m->len);
            if (!q)
                return FND_E_LIMIT;
            for (uint32_t i = 0; i < m->len; ++i)
                q->wbuf[i] = data[i];
        }
        return ANSWERED; /* answered when the master has read enough */
    case FND_ST_STAT: {
        fnd_stat_t st = {FND_TYPE_CONSOLE};
        for (uint32_t i = 0; i < sizeof st; ++i)
            out[i] = ((const uint8_t *)&st)[i];
        reply(r->token, FND_OK, 0, 0, 0, out, sizeof st);
        return ANSWERED;
    }
    case FND_ST_SYNC:
        return FND_OK;
    case FND_CON_SET_MODE:
        if (m->a0 > FND_CON_RAW_NOBREAK)
            return FND_E_BAD_ARG;
        p->mode = m->a0;
        return FND_OK;
    case FND_CON_BREAK_WAIT:
        if (!p->master_open)
            return FND_E_PEER_GONE;
        if (p->break_token)
            return FND_E_BUSY;
        p->break_token = r->token;
        p->break_badge = r->badge;
        return ANSWERED;
    case FND_CON_CLEAR:
        out_try(p, "\033[2J\033[H", 7);
        return FND_OK;
    case FND_CON_GET_SIZE:
        a[0] = p->cols;
        a[1] = p->rows;
        return FND_OK;
    case FND_CON_SET_CURSOR: {
        if (m->a0 >= p->cols || m->a1 >= p->rows)
            return FND_E_BAD_ARG;
        uint32_t n = 0;
        esc[n++] = 27;
        esc[n++] = '[';
        n += put_number(esc + n, m->a1 + 1u);
        esc[n++] = ';';
        n += put_number(esc + n, m->a0 + 1u);
        esc[n++] = 'H';
        out_try(p, esc, n);
        return FND_OK;
    }
    case FND_CON_SET_COLOR: {
        if (m->a0 > 15 || m->a1 > 15)
            return FND_E_BAD_ARG;
        uint32_t n = 0;
        esc[n++] = 27;
        esc[n++] = '[';
        esc[n++] = '0';
        esc[n++] = ';';
        n += put_number(esc + n, m->a0 < 8 ? 30u + m->a0 : 90u + m->a0 - 8u);
        esc[n++] = ';';
        n += put_number(esc + n, m->a1 < 8 ? 40u + m->a1 : 100u + m->a1 - 8u);
        esc[n++] = 'm';
        out_try(p, esc, n);
        return FND_OK;
    }
    case FND_CON_GET_DISPLAY:
        a[0] = FND_CON_DISPLAY_80;
        return FND_OK;
    default:
        /* CON_GET_CURSOR, CON_KEY_STATE (no physical keys), CON_SET_DISPLAY and the layout belong to the screen. */
        return FND_E_UNSUPPORTED;
    }
}

/* Handles one request; returns 1 if it was answered (or will be later), else 0 with *result set. */
static int handle(fnd_handle port, const fnd_recv *r, int32_t *result, uint32_t a[3]) {
    if (r->badge & LOOKUP_BADGE) {
        if (r->msg.op != FND_DEV_OPEN) {
            *result = FND_E_UNSUPPORTED;
            return 0;
        }
        *result = dev_open(port, r->token, r->msg.a0, r->msg.a1);
        return *result == FND_OK;
    }
    struct stream *s = find_stream(r->badge);
    if (!s) {
        *result = FND_E_BAD_HANDLE;
        return 0;
    }
    int32_t v = s->kind == KIND_MASTER ? master_op(s, r, a) : slave_op(s, r, a);
    if (v == ANSWERED)
        return 1;
    *result = v;
    return 0;
}

/* CLIENT_GONE (§4.3): the last handle of a stream closed. */
static void client_gone(uint32_t badge) {
    struct stream *s = find_stream(badge);
    if (!s)
        return;
    uint32_t index = s->pty;
    struct pty *p = &ptys[index];
    uint32_t kind = s->kind;
    s->badge = 0;
    for (uint32_t i = 0; i < PENDING; ++i) { /* requests of the stream that is gone */
        if (pending[i].badge == badge)
            pending[i].badge = 0;
    }
    if (kind == KIND_MASTER) {
        p->master_open = 0;
        hangup(p, index);
    } else {
        --p->slave_streams;
        if (p->break_token && p->break_badge == badge)
            p->break_token = 0;
        settle(p, index);
    }
    release_if_free(p);
}

int main(void) {
    fnd_init();
    int32_t port = fnd_sys_port_create();
    if (port < 0 || fnd_sys_svc_register("dev.pty", port) != FND_OK)
        fnd_exit(FND_E_BAD_HANDLE);
    uint32_t timeout = FND_FOREVER;
    for (;;) {
        fnd_recv r = {{0}, (uint32_t)(uintptr_t)data, sizeof data, 0, 0, 0, 0, timeout, 0};
        int32_t status = fnd_sys_ipc_recv((uint32_t)port, &r);
        if (status == FND_OK && r.token == 0) {
            if (r.msg.op == FND_NOTIFY_CLIENT_GONE)
                client_gone(r.badge);
        } else if (status == FND_OK) {
            int32_t result;
            uint32_t a[3] = {0, 0, 0};
            r.msg.buf = 0; /* the data is in data[] */
            if (!handle((fnd_handle)port, &r, &result, a))
                reply(r.token, result, a[0], a[1], a[2], 0, 0);
        }
        timeout = poll_escapes() ? POLL_TICKS : FND_FOREVER;
        /* Output may have been added by any request (a write, an echo, CON_CLEAR): wake the master reads. */
        for (uint32_t i = 0; i < PTYS; ++i) {
            if (ptys[i].used)
                settle(&ptys[i], i);
        }
    }
}
