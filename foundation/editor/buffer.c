/* The text of /bin/edit: lines, undo history, files (edit.h). */
#include "edit.h"

#define FILE_LIMIT (4u * 1024u * 1024u)
#define CLASS_MIN 4u  /* 16 bytes */
#define CLASS_MAX 14u /* 16 KiB; larger blocks come straight from the heap */
#define CHUNK (64u * 1024u)
#define UNDO_RECORDS 20000u
#define UNDO_BYTES (1024u * 1024u)

static void *free_list[CLASS_MAX + 1u];
static char *chunk;
static uint32_t chunk_left;
static uint32_t versions, serials;

/* Words when both ends allow it: byte loops cost about 25 instructions a byte. */
void ed_copy(void *to, const void *from, uint32_t len) {
    char *d = to;
    const char *s = from;
    if (!(((uint32_t)(uintptr_t)d | (uint32_t)(uintptr_t)s) & 3u)) {
        for (; len >= 4u; len -= 4u, d += 4, s += 4)
            *(uint32_t *)d = *(const uint32_t *)s;
    }
    while (len--)
        *d++ = *s++;
}

void *ed_alloc(uint32_t size, uint32_t *cap) {
    if (size > 1u << CLASS_MAX) {
        void *p = fnd_mem_alloc(size);
        if (p)
            *cap = size;
        return p;
    }
    uint32_t class = CLASS_MIN;
    while (1u << class < size)
        ++class;
    uint32_t bytes = 1u << class;
    void *p = free_list[class];
    if (p) {
        free_list[class] = *(void **)p;
    } else {
        if (chunk_left < bytes) {
            char *fresh = fnd_mem_alloc(CHUNK);
            if (!fresh)
                return 0;
            chunk = fresh;
            chunk_left = CHUNK;
        }
        p = chunk;
        chunk += bytes;
        chunk_left -= bytes;
    }
    *cap = bytes;
    return p;
}

void ed_free(void *p, uint32_t cap) {
    if (!p || !cap)
        return;
    if (cap > 1u << CLASS_MAX) {
        fnd_mem_free(p);
        return;
    }
    uint32_t class = CLASS_MIN;
    while (1u << class < cap)
        ++class;
    *(void **)p = free_list[class];
    free_list[class] = p;
}

/* ---- lines ---- */

#define LINE_BLOCK 32u

static line_t *line_new(const char *data, uint32_t len, int borrow) {
    uint32_t got;
    line_t *l = ed_alloc(LINE_BLOCK, &got);
    if (!l)
        return 0;
    l->len = len;
    l->cap = 0;
    l->data = (char *)data;
    l->ver = ++versions;
    l->state = 0;
    if (!borrow) {
        l->data = ed_alloc(len ? len : 1u, &l->cap);
        if (!l->data) {
            ed_free(l, LINE_BLOCK);
            return 0;
        }
        ed_copy(l->data, data, len);
    }
    return l;
}

static void line_free(line_t *l) {
    ed_free(l->data, l->cap);
    ed_free(l, LINE_BLOCK);
}

/* Makes the line's data its own with room for len bytes, and for what it
 * holds now: a caller about to shorten the line may ask for less. */
static int line_reserve(line_t *l, uint32_t len) {
    if (len < l->len)
        len = l->len;
    if (l->cap >= len && l->cap)
        return 1;
    uint32_t cap, want = len < 16u ? 16u : len;
    if (want > 1u << CLASS_MAX)
        want += want / 2u; /* long lines: do not copy on every key */
    char *data = ed_alloc(want, &cap);
    if (!data)
        return 0;
    ed_copy(data, l->data, l->len);
    ed_free(l->data, l->cap);
    l->data = data;
    l->cap = cap;
    return 1;
}

static int lines_reserve(buffer_t *b, uint32_t count) {
    if (count * sizeof(line_t *) <= b->cap_bytes)
        return 1;
    uint32_t cap;
    line_t **lines = ed_alloc((count + count / 2u + 16u) * (uint32_t)sizeof(line_t *), &cap);
    if (!lines)
        return 0;
    ed_copy(lines, b->lines, b->count * (uint32_t)sizeof(line_t *));
    ed_free(b->lines, b->cap_bytes);
    b->lines = lines;
    b->cap_bytes = cap;
    return 1;
}

static void touched(buffer_t *b, uint32_t y) {
    if (b->state_valid > y + 1u)
        b->state_valid = y + 1u;
}

/* ---- raw edits ---- */

/* Inserts text (which may hold newlines) at a position. Everything that can
 * fail happens before the buffer changes. */
static int raw_insert(buffer_t *b, pos_t at, const char *text, uint32_t len, pos_t *end) {
    uint32_t breaks = 0, first = len, last = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (text[i] == '\n') {
            if (!breaks)
                first = i;
            ++breaks;
            last = i + 1u;
        }
    }
    line_t *l = b->lines[at.y];
    uint32_t tail = l->len - at.x;
    if (!breaks) {
        if (!line_reserve(l, l->len + len))
            return 0;
        for (uint32_t i = tail; i-- > 0;)
            l->data[at.x + len + i] = l->data[at.x + i];
        ed_copy(l->data + at.x, text, len);
        l->len += len;
        l->ver = ++versions;
        end->y = at.y;
        end->x = at.x + len;
        touched(b, at.y);
        return 1;
    }
    if (!lines_reserve(b, b->count + breaks) || !line_reserve(l, at.x + first))
        return 0;
    /* Move the lines below down, then fill the gap. */
    for (uint32_t i = b->count; i-- > at.y + 1u;)
        b->lines[i + breaks] = b->lines[i];
    uint32_t start = first + 1u, made = 0;
    for (; made < breaks; ++made) {
        uint32_t stop = start;
        while (stop < len && text[stop] != '\n')
            ++stop;
        line_t *n;
        if (made + 1u == breaks) { /* the last one takes the old tail */
            uint32_t head = len - last;
            n = line_new("", 0, 0);
            if (n && !line_reserve(n, head + tail)) {
                line_free(n);
                n = 0;
            }
            if (n) {
                ed_copy(n->data, text + last, head);
                for (uint32_t i = 0; i < tail; ++i)
                    n->data[head + i] = l->data[at.x + i];
                n->len = head + tail;
                end->y = at.y + breaks;
                end->x = head;
            }
        } else {
            n = line_new(text + start, stop - start, 0);
        }
        if (!n)
            break;
        b->lines[at.y + 1u + made] = n;
        start = stop + 1u;
    }
    if (made < breaks) { /* out of memory: take the new lines out again */
        for (uint32_t i = 0; i < made; ++i)
            line_free(b->lines[at.y + 1u + i]);
        for (uint32_t i = at.y + 1u; i < b->count; ++i)
            b->lines[i] = b->lines[i + breaks];
        return 0;
    }
    /* line_reserve above made room for the head of the first line. */
    ed_copy(l->data + at.x, text, first);
    l->len = at.x + first;
    l->ver = ++versions;
    b->count += breaks;
    touched(b, at.y);
    return 1;
}

static int raw_delete(buffer_t *b, pos_t from, pos_t to) {
    line_t *a = b->lines[from.y], *z = b->lines[to.y];
    uint32_t tail = z->len - to.x;
    if (!line_reserve(a, from.x + tail))
        return 0;
    for (uint32_t i = 0; i < tail; ++i) /* forwards: safe when a == z */
        a->data[from.x + i] = z->data[to.x + i];
    a->len = from.x + tail;
    a->ver = ++versions;
    uint32_t gone = to.y - from.y;
    if (gone) {
        for (uint32_t i = from.y + 1u; i <= to.y; ++i)
            line_free(b->lines[i]);
        for (uint32_t i = from.y + 1u; i + gone < b->count; ++i)
            b->lines[i] = b->lines[i + gone];
        b->count -= gone;
    }
    touched(b, from.y);
    return 1;
}

uint32_t buf_extract(const buffer_t *b, pos_t from, pos_t to, char *out) {
    uint32_t n = 0;
    for (uint32_t y = from.y; y <= to.y; ++y) {
        const line_t *l = b->lines[y];
        uint32_t a = y == from.y ? from.x : 0, z = y == to.y ? to.x : l->len;
        if (out)
            ed_copy(out + n, l->data + a, z - a);
        n += z - a;
        if (y != to.y) {
            if (out)
                out[n] = '\n';
            ++n;
        }
    }
    return n;
}

/* ---- history ---- */

static void history_clear(history_t *h) {
    for (uint32_t i = 0; i < h->count; ++i)
        ed_free(h->items[i].text, h->items[i].cap);
    h->count = 0;
    h->bytes = 0;
}

static int history_push(history_t *h, const change_t *c) {
    if (h->count == h->cap) {
        uint32_t want = h->cap ? h->cap * 2u : 64u, bytes;
        change_t *items = ed_alloc(want * (uint32_t)sizeof *items, &bytes);
        if (!items)
            return 0;
        ed_copy(items, h->items, h->count * (uint32_t)sizeof *items);
        ed_free(h->items, h->cap * (uint32_t)sizeof *items);
        h->items = items;
        h->cap = bytes / (uint32_t)sizeof *items;
        /* ed_free takes the size back through the same class. */
    }
    h->items[h->count++] = *c;
    h->bytes += c->len;
    return 1;
}

/* Drops the oldest half once the history is too big. */
static void history_trim(buffer_t *b) {
    history_t *h = &b->undo;
    if (h->count < UNDO_RECORDS && h->bytes < UNDO_BYTES)
        return;
    uint32_t drop = (h->count + 1u) / 2u;
    while (drop < h->count && h->items[drop].group == h->items[drop - 1u].group)
        ++drop;
    b->base_serial = h->items[drop - 1u].serial;
    for (uint32_t i = 0; i < drop; ++i) {
        h->bytes -= h->items[i].len;
        ed_free(h->items[i].text, h->items[i].cap);
    }
    for (uint32_t i = drop; i < h->count; ++i)
        h->items[i - drop] = h->items[i];
    h->count -= drop;
}

static uint32_t top_serial(const buffer_t *b) {
    return b->undo.count ? b->undo.items[b->undo.count - 1u].serial : b->base_serial;
}

int buf_modified(const buffer_t *b) { return top_serial(b) != b->saved_serial; }

/* Records an edit; without memory for it the history is dropped, and the
 * buffer stays marked as modified. */
static void record(buffer_t *b, change_t *c) {
    c->serial = ++serials;
    history_clear(&b->redo);
    if (!c->text || !history_push(&b->undo, c)) {
        ed_free(c->text, c->cap);
        history_clear(&b->undo);
        b->base_serial = c->serial;
        return;
    }
    history_trim(b);
}

int buf_insert(buffer_t *b, pos_t at, const char *text, uint32_t len, uint32_t group, pos_t *end) {
    pos_t stop = at;
    if (!len) {
        *end = at;
        return 1;
    }
    change_t c = {1, group, 0, at, at, at, 0, len, 0};
    c.text = ed_alloc(len, &c.cap);
    if (c.text)
        ed_copy(c.text, text, len);
    if (!raw_insert(b, at, text, len, &stop)) {
        ed_free(c.text, c.cap);
        return 0;
    }
    c.to = stop;
    record(b, &c);
    *end = stop;
    return 1;
}

int buf_delete(buffer_t *b, pos_t from, pos_t to, uint32_t group) {
    uint32_t len = buf_extract(b, from, to, 0);
    if (!len)
        return 1;
    change_t c = {0, group, 0, from, to, to, 0, len, 0};
    c.text = ed_alloc(len, &c.cap);
    if (c.text)
        buf_extract(b, from, to, c.text);
    if (!raw_delete(b, from, to)) {
        ed_free(c.text, c.cap);
        return 0;
    }
    record(b, &c);
    return 1;
}

/* Moves one group from one history to the other, applying it. */
static int replay(buffer_t *b, history_t *from, history_t *to, int undo, pos_t *cursor) {
    if (!from->count)
        return 0;
    uint32_t group = from->items[from->count - 1u].group;
    while (from->count && from->items[from->count - 1u].group == group) {
        change_t c = from->items[from->count - 1u];
        pos_t end;
        int insert = c.insert != (uint32_t)undo; /* undo inverts */
        if (insert ? !raw_insert(b, c.from, c.text, c.len, &end) : !raw_delete(b, c.from, c.to))
            break;
        --from->count;
        from->bytes -= c.len;
        *cursor = undo ? c.before : (c.insert ? c.to : c.from);
        if (!history_push(to, &c)) {
            ed_free(c.text, c.cap);
            history_clear(to);
        }
    }
    return 1;
}

int buf_undo(buffer_t *b, pos_t *cursor) { return replay(b, &b->undo, &b->redo, 1, cursor); }
int buf_redo(buffer_t *b, pos_t *cursor) { return replay(b, &b->redo, &b->undo, 0, cursor); }

/* ---- buffers and files ---- */

static void drop_lines(buffer_t *b) {
    for (uint32_t i = 0; i < b->count; ++i)
        line_free(b->lines[i]);
    b->count = 0;
    fnd_mem_free(b->file);
    b->file = 0;
}

static int add_line(buffer_t *b, const char *data, uint32_t len, int borrow) {
    if (!lines_reserve(b, b->count + 1u))
        return 0;
    line_t *l = line_new(data, len, borrow);
    if (!l)
        return 0;
    b->lines[b->count++] = l;
    return 1;
}

buffer_t *buf_new(void) {
    buffer_t *b = fnd_mem_alloc(sizeof *b);
    if (!b)
        return 0;
    for (uint32_t i = 0; i < sizeof *b / 4u; ++i)
        ((uint32_t *)b)[i] = 0;
    b->final_newline = 1;
    if (!add_line(b, "", 0, 0)) {
        buf_free(b);
        return 0;
    }
    return b;
}

void buf_free(buffer_t *b) {
    if (!b)
        return;
    drop_lines(b);
    ed_free(b->lines, b->cap_bytes);
    history_clear(&b->undo);
    history_clear(&b->redo);
    ed_free(b->undo.items, b->undo.cap * (uint32_t)sizeof(change_t));
    ed_free(b->redo.items, b->redo.cap * (uint32_t)sizeof(change_t));
    fnd_mem_free(b);
}

static int set_path(buffer_t *b, const char *path) {
    uint32_t n = 0;
    while (path[n])
        ++n;
    if (n >= PATH_CAP)
        return 0;
    for (uint32_t i = 0; i <= n; ++i)
        b->path[i] = path[i];
    b->lang = syntax_detect(b->path);
    return 1;
}

/* CRLF mode only when every LF follows a CR: a mixed file keeps its bytes. */
static uint32_t detect_crlf(const char *s, uint32_t len) {
    uint32_t seen = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (s[i] != '\n')
            continue;
        if (!i || s[i - 1u] != '\r')
            return 0;
        seen = 1;
    }
    return seen;
}

fnd_status buf_load(buffer_t *b, const char *path) {
    if (!set_path(b, path))
        return FND_E_LIMIT;
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status == FND_E_NOT_FOUND)
        return FND_OK;
    if (status != FND_OK)
        return status;
    if (st.type == FND_TYPE_DIR)
        return FND_E_IS_DIR;
    if (st.type != FND_TYPE_FILE)
        return FND_E_UNSUPPORTED;
    if (st.size_hi || st.size_lo > FILE_LIMIT)
        return FND_E_LIMIT;
    uint32_t size = st.size_lo;
    if (!size)
        return FND_OK;
    char *file = fnd_mem_alloc(size);
    if (!file)
        return FND_E_NO_MEMORY;
    fnd_handle h = 0;
    uint32_t done = 0;
    status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    while (status == FND_OK && done < size) {
        uint32_t got = 0, want = size - done > FND_IPC_MAX_DATA ? FND_IPC_MAX_DATA : size - done;
        status = fnd_read(h, file + done, want, &got);
        if (status == FND_OK && !got)
            break;
        done += got;
    }
    if (h)
        fnd_close(h);
    if (status != FND_OK) {
        fnd_mem_free(file);
        return status;
    }
    drop_lines(b);
    b->file = file;
    uint32_t at = 0;
    if (done >= 3u && (uint8_t)file[0] == 0xEFu && (uint8_t)file[1] == 0xBBu && (uint8_t)file[2] == 0xBFu) {
        b->bom = 1;
        at = 3;
    }
    b->crlf = detect_crlf(file + at, done - at);
    b->final_newline = done > at && file[done - 1u] == '\n';
    while (at < done) {
        uint32_t end = at;
        while (end < done && file[end] != '\n')
            ++end;
        uint32_t len = end - at;
        if (b->crlf && end < done)
            --len;
        if (!add_line(b, file + at, len, 1))
            return FND_E_NO_MEMORY;
        at = end + 1u;
    }
    b->lone_newline = b->final_newline && b->count == 1u && !b->lines[0]->len;
    if (!b->count && !add_line(b, "", 0, 0))
        return FND_E_NO_MEMORY;
    return FND_OK;
}

struct writer {
    fnd_handle h;
    fnd_status status;
    uint32_t len;
    char data[FND_IPC_MAX_DATA];
};

static void write_flush(struct writer *w) {
    uint32_t done = 0;
    while (w->status == FND_OK && done < w->len) {
        uint32_t put = 0;
        w->status = fnd_write(w->h, w->data + done, w->len - done, &put);
        if (w->status == FND_OK && !put)
            w->status = FND_E_IO;
        done += put;
    }
    w->len = 0;
}

static void write_bytes(struct writer *w, const char *s, uint32_t len) {
    while (len && w->status == FND_OK) {
        uint32_t room = (uint32_t)sizeof w->data - w->len, n = len < room ? len : room;
        ed_copy(w->data + w->len, s, n);
        w->len += n;
        s += n;
        len -= n;
        if (w->len == sizeof w->data)
            write_flush(w);
    }
}

fnd_status buf_save(buffer_t *b) {
    static struct writer w;
    w.status = FND_OK;
    w.len = 0;
    fnd_status status = fnd_file_open(b->path, FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC,
                                      FND_MODE_DEFAULT, &w.h);
    if (status != FND_OK)
        return status;
    if (b->bom)
        write_bytes(&w, "\xEF\xBB\xBF", 3);
    for (uint32_t y = 0; y < b->count; ++y) {
        write_bytes(&w, b->lines[y]->data, b->lines[y]->len);
        /* An empty buffer is an empty file, unless it was read as one newline. */
        if (y + 1u < b->count ||
            (b->final_newline && (b->count > 1u || b->lines[0]->len || b->lone_newline))) {
            if (b->crlf)
                write_bytes(&w, "\r", 1);
            write_bytes(&w, "\n", 1);
        }
    }
    write_flush(&w);
    if (w.status == FND_OK)
        w.status = fnd_sync(w.h);
    fnd_close(w.h);
    if (w.status == FND_OK)
        b->saved_serial = top_serial(b);
    return w.status;
}
