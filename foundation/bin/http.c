/* http [-b ADDR[:SOCK]] [-i] [-I] [-d DATA] URL
 *
 * Fetches URL through the CNET HTTP bridge (doc/spec_NET_http.md) and writes the body to standard output.
 * -i also prints the response head, -I sends HEAD and prints only the head, -d DATA sends a POST. The exit
 * status is 1 for a 4xx or 5xx response. */
#include <foundation/libhttp.h>
#include <foundation/sys.h>

#include "cmd.h"

#define USAGE "http [-b ADDR[:SOCK]] [-i] [-I] [-d DATA] URL"
#define HEAD_TICKS 60000u

static http_conn conn;
static uint8_t chunk[1024];

static void print_num(int32_t v) { cmd_out_dec(v, 0); }

static void print_head(const http_response *r) {
    cmd_out("HTTP ");
    print_num(r->status);
    cmd_out("\nContent-Type: ");
    cmd_out(r->content_type);
    if (r->content_length != 0xFFFFFFFFu) {
        cmd_out("\nContent-Length: ");
        print_num((int32_t)r->content_length);
    }
    if (r->location[0]) {
        cmd_out("\nContent-Location: ");
        cmd_out(r->location);
    }
    if (r->truncated) cmd_out("\nX-Bridge-Truncated: 1");
    cmd_out("\n\n");
}

static int32_t http_main(uint32_t argc) {
    const char *bridge_text = ".FF04", *url = 0, *data = 0;
    int show_head = 0, head_only = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *a = fnd_argv(i);
        if (a[0] == '-' && a[1] == 'b' && !a[2] && i + 1u < argc) bridge_text = fnd_argv(++i);
        else if (a[0] == '-' && a[1] == 'd' && !a[2] && i + 1u < argc) data = fnd_argv(++i);
        else if (a[0] == '-' && a[1] == 'i' && !a[2]) show_head = 1;
        else if (a[0] == '-' && a[1] == 'I' && !a[2]) head_only = 1;
        else if (a[0] == '-' || url) return cmd_usage(USAGE);
        else url = a;
    }
    if (!url) return cmd_usage(USAGE);
    uint32_t bridge = 0, socket = HTTP_DEFAULT_SOCKET;
    if (cnet_parse_endpoint(bridge_text, &bridge, &socket) != FND_OK) return cmd_report("http", bridge_text, FND_E_BAD_ARG);
    const char *method = head_only ? "HEAD" : data ? "POST" : "GET";
    uint32_t dlen = data ? cmd_len(data) : 0;
    int32_t st = http_begin(&conn, bridge, socket, method, url,
                            data ? "Content-Type: application/x-www-form-urlencoded\r\n" : 0, data, dlen);
    if (st != FND_OK) return cmd_report("http", bridge_text, st);
    http_response r;
    st = http_head(&conn, &r, HEAD_TICKS);
    if (st != FND_OK) {
        http_end(&conn);
        return cmd_report("http", url, st);
    }
    if (show_head || head_only) print_head(&r);
    while (!head_only) {
        uint32_t got = 0, put;
        st = http_read(&conn, chunk, sizeof chunk, &got, 0);
        if (st == FND_END) break;
        if (st != FND_OK) {
            http_end(&conn);
            return cmd_report("http", url, st);
        }
        fnd_write(fnd_std_out(), chunk, got, &put);
    }
    http_end(&conn);
    return r.status >= 400 ? 1 : 0;
}

CMD_MAIN(http_main)
