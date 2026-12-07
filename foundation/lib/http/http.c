/* libhttp: client of the CNET HTTP bridge (foundation/include/foundation/libhttp.h). */
#include <foundation/libhttp.h>
#include <foundation/sys.h>

static uint32_t now(void) { return (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO); }

static uint32_t slen(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

/* Queues all of data, polling until the stream takes it. */
static int32_t send_all(l3p_assoc *a, const uint8_t *data, uint32_t len, uint32_t ticks) {
    uint32_t start = now();
    while (len) {
        int32_t st = l3p_poll(a);
        if (st != FND_OK) return st;
        uint32_t put = 0;
        st = l3p_write(a, data, len, &put);
        if (st != FND_OK && st != FND_E_WOULD_BLOCK) return st;
        data += put, len -= put;
        if (len) {
            if (now() - start > ticks) return FND_E_TIMEOUT;
            if (!put) fnd_sys_sleep(1);
        }
    }
    return FND_OK;
}

static uint32_t put_str(uint8_t *dst, uint32_t at, uint32_t cap, const char *s) {
    while (*s && at < cap) dst[at++] = (uint8_t)*s++;
    return at;
}

int32_t http_begin(http_conn *c, uint32_t bridge, uint32_t socket, const char *method, const char *url,
                   const char *headers, const void *body, uint32_t body_len) {
    c->head_len = c->body_off = c->state = c->peer_eof = 0;
    uint32_t ulen = slen(url);
    if (ulen > 2048u) return FND_E_BAD_ARG;
    int32_t st = l3p_open(bridge, socket, L3P_KIND_STREAM, 0, &c->assoc);
    if (st != FND_OK) return st;
    /* The request head is built piecewise in c->head (it is free until the response arrives). */
    uint8_t *h = c->head;
    uint32_t n = 0;
    const uint32_t cap = HTTP_HEAD_MAX;
    n = put_str(h, n, cap, method);
    n = put_str(h, n, cap, " ");
    if (n + ulen + 64u > cap) return FND_E_LIMIT;
    n = put_str(h, n, cap, url);
    n = put_str(h, n, cap, " HTTP/1.0\r\n");
    if (headers) {
        if (n + slen(headers) + 64u > cap) return FND_E_LIMIT;
        n = put_str(h, n, cap, headers);
    }
    if (body_len) {
        char digits[12];
        uint32_t d = sizeof digits, v = body_len;
        digits[--d] = 0;
        do digits[--d] = (char)('0' + v % 10u); while (v /= 10u);
        n = put_str(h, n, cap, "Content-Length: ");
        n = put_str(h, n, cap, digits + d);
        n = put_str(h, n, cap, "\r\n");
    }
    n = put_str(h, n, cap, "\r\n");
    st = send_all(&c->assoc, h, n, 10000);
    if (st == FND_OK && body_len) st = send_all(&c->assoc, (const uint8_t *)body, body_len, 10000);
    if (st == FND_OK) st = l3p_shutdown(&c->assoc);
    if (st != FND_OK) l3p_abort(&c->assoc);
    return st;
}

static char lc(char ch) { return (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch; }

/* Is the header line at p (length n) "name: value"? Returns the value start or 0. */
static const char *header_value(const char *p, uint32_t n, const char *name, uint32_t *vlen) {
    uint32_t i = 0;
    while (name[i]) {
        if (i >= n || lc(p[i]) != name[i]) return 0;
        ++i;
    }
    if (i >= n || p[i] != ':') return 0;
    ++i;
    while (i < n && (p[i] == ' ' || p[i] == '\t')) ++i;
    *vlen = n - i;
    return p + i;
}

static void copy_value(char *dst, uint32_t cap, const char *src, uint32_t n) {
    if (n >= cap) n = cap - 1u;
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
    dst[n] = 0;
}

static int32_t parse_head(http_conn *c, http_response *r, uint32_t end) {
    const char *p = (const char *)c->head;
    r->status = 0, r->content_length = 0xFFFFFFFFu, r->truncated = 0;
    r->content_type[0] = r->location[0] = 0;
    uint32_t i = 0;
    /* status line: HTTP/1.x CODE ... */
    while (i < end && p[i] != ' ' && p[i] != '\r') ++i;
    if (i >= end || p[0] != 'H') return FND_E_FORMAT;
    while (i < end && p[i] == ' ') ++i;
    int32_t code = 0;
    uint32_t digits = 0;
    while (i < end && p[i] >= '0' && p[i] <= '9') code = code * 10 + (p[i++] - '0'), ++digits;
    if (digits != 3u) return FND_E_FORMAT;
    r->status = code;
    while (i < end && p[i] != '\n') ++i;
    ++i;
    while (i < end) {
        uint32_t b = i;
        while (i < end && p[i] != '\r' && p[i] != '\n') ++i;
        uint32_t n = i - b, vlen;
        const char *v;
        if ((v = header_value(p + b, n, "content-type", &vlen))) copy_value(r->content_type, sizeof r->content_type, v, vlen);
        else if ((v = header_value(p + b, n, "content-location", &vlen))) copy_value(r->location, sizeof r->location, v, vlen);
        else if ((v = header_value(p + b, n, "content-length", &vlen))) {
            uint32_t x = 0;
            for (uint32_t k = 0; k < vlen && v[k] >= '0' && v[k] <= '9'; ++k) x = x * 10u + (uint32_t)(v[k] - '0');
            r->content_length = x;
        } else if ((v = header_value(p + b, n, "x-bridge-truncated", &vlen))) r->truncated = vlen && v[0] == '1';
        while (i < end && (p[i] == '\r' || p[i] == '\n')) ++i;
    }
    return FND_OK;
}

int32_t http_head(http_conn *c, http_response *r, uint32_t ticks) {
    uint32_t start = now();
    c->head_len = 0;
    for (;;) {
        int32_t st = l3p_poll(&c->assoc);
        if (st != FND_OK) return st;
        uint32_t got = 0;
        st = l3p_read(&c->assoc, c->head + c->head_len, HTTP_HEAD_MAX - c->head_len, &got);
        if (st == FND_END) {
            c->peer_eof = 1;
            return FND_E_FORMAT; /* closed before the end of the head */
        }
        if (st == FND_OK) {
            uint32_t from = c->head_len > 3u ? c->head_len - 3u : 0;
            c->head_len += got;
            for (uint32_t i = from; i + 3u < c->head_len; ++i) {
                if (c->head[i] == '\r' && c->head[i + 1] == '\n' && c->head[i + 2] == '\r' && c->head[i + 3] == '\n') {
                    c->body_off = i + 4u;
                    return parse_head(c, r, i);
                }
            }
            if (c->head_len >= HTTP_HEAD_MAX) return FND_E_FORMAT;
            continue;
        }
        if (now() - start > ticks) return FND_E_TIMEOUT;
        fnd_sys_sleep(1);
    }
}

int32_t http_read(http_conn *c, void *buf, uint32_t cap, uint32_t *got, uint32_t flags) {
    uint8_t *out = (uint8_t *)buf;
    if (c->body_off < c->head_len) { /* body bytes that arrived with the head */
        uint32_t n = c->head_len - c->body_off;
        if (n > cap) n = cap;
        for (uint32_t i = 0; i < n; ++i) out[i] = c->head[c->body_off + i];
        c->body_off += n;
        *got = n;
        return FND_OK;
    }
    for (;;) {
        int32_t st = l3p_poll(&c->assoc);
        if (st != FND_OK) return st;
        st = l3p_read(&c->assoc, out, cap, got);
        if (st != FND_E_WOULD_BLOCK) return st; /* FND_OK or FND_END */
        if (flags & HTTP_NONBLOCK) return st;
        fnd_sys_sleep(1);
    }
}

void http_end(http_conn *c) {
    l3p_info_t info;
    l3p_info(&c->assoc, &info);
    if (info.state == L3P_OPEN) l3p_close(&c->assoc);
    else l3p_abort(&c->assoc);
}
