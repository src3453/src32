#ifndef FOUNDATION_LIBHTTP_H
#define FOUNDATION_LIBHTTP_H
#include <foundation/l3p.h>

/* libhttp: a client of the CNET HTTP bridge (doc/spec_NET_http.md). Source library: programs link
 * lib/http/http.c (and lib/cnet/cnet.c) and import the WAL l3p; there is no WAL "http".
 *
 * One http_conn is one request: http_begin sends it over an L3P stream to the bridge, http_head waits for
 * the response head, http_read returns the body, http_end closes. The bridge does TLS, redirects, gzip and
 * chunked decoding and converts text to UTF-8, so the body is exactly what the page shows. All calls block
 * (they poll and sleep one tick at a time) except http_read with HTTP_NONBLOCK. */

#define HTTP_HEAD_MAX 3072u
#define HTTP_DEFAULT_NODE 0xFF04u /* NODE of the bridge on this network (NET 0) */
#define HTTP_DEFAULT_SOCKET 80u
#define HTTP_NONBLOCK 1u

typedef struct {
    int32_t status;           /* 200, 404, ...; the bridge's own errors use 400, 403, 413, 502, 504 */
    uint32_t content_length;  /* body bytes (what the bridge sends), or 0xFFFFFFFF if absent */
    uint32_t truncated;       /* the bridge cut the body at its --max-body */
    char content_type[80];    /* "text/html; charset=utf-8" */
    char location[512];       /* Content-Location: the URL after redirects, or "" */
} http_response;

typedef struct {
    l3p_assoc assoc;
    uint8_t head[HTTP_HEAD_MAX];
    uint32_t head_len, body_off, state, peer_eof;
} http_conn;

/* Sends "METHOD url" (GET, HEAD or POST) with the extra header lines in headers (each ended by "\r\n", or
 * 0) and, for POST, the body. bridge is NET << 16 | NODE (0 NET: this network). */
int32_t http_begin(http_conn *c, uint32_t bridge, uint32_t socket, const char *method, const char *url,
                   const char *headers, const void *body, uint32_t body_len);
/* Waits for the response head and fills r. FND_E_TIMEOUT after `ticks` ticks; FND_E_FORMAT for a bad head. */
int32_t http_head(http_conn *c, http_response *r, uint32_t ticks);
/* Body bytes: FND_OK with *got > 0, FND_E_WOULD_BLOCK (only with HTTP_NONBLOCK), or FND_END at the end. */
int32_t http_read(http_conn *c, void *buf, uint32_t cap, uint32_t *got, uint32_t flags);
void http_end(http_conn *c);

#endif
