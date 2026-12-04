/* CNET without a card (doc/spec_SLINK.md §8.1): the node of doc/spec_NET.md in
 * the kernel. Link frames travel over SLINK, whose host relays them to a UDP
 * segment. cnet.c uses this in place of the card's registers, so the result
 * codes of the card (spec_NET §6.3) are kept. */
#include "internal.h"
#include <foundation/cnet.h>

#define HANDLES 16u
#define QUEUE 8u
#define BUFFERS 32u /* shared by all sockets */
#define LINK_DATAGRAM 0x01u
#define LINK_PROBE 0x81u
#define LINK_IN_USE 0x82u
#define PROBES 4u
#define PROBE_TICKS 2u /* 20 ms */
#define MAX_RETRIES 32u

enum { ADDR_IDLE, ADDR_PROBING, ADDR_READY, ADDR_CONFLICT };

static struct cnet_datagram buffers[BUFFERS];
static uint8_t buffer_used[BUFFERS];
static struct { uint8_t open, socket, head, count; uint8_t queue[QUEUE]; } sockets[HANDLES];

static uint32_t enabled, link, network, seed, address, node, nonce, probes, retries, probe_at;
static int32_t fixed_node = -1;
static uint8_t out[8u + 16u + FND_CNET_MTU];

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

static uint32_t next_random(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

/* Sends out[8 .. 8 + len) as the payload of a link frame. */
static int send_link(uint32_t dst, uint32_t src, uint32_t type, uint32_t len) {
    put16(out, dst);
    put16(out + 2, src);
    out[4] = (uint8_t)type;
    out[5] = 0;
    put16(out + 6, len);
    return slink_cnet_send(out, 8u + len);
}

static uint32_t datagram_crc(const uint8_t *d, uint32_t len) {
    uint8_t header[16];
    for (uint32_t i = 0; i < 16u; ++i) header[i] = d[i];
    header[0] &= 0xF0u;
    header[4] = header[5] = 0;
    return slink_crc16(slink_crc16(0xFFFFu, header, 16), d + 16, len - 16u);
}

/* ---- node acquisition (spec_NET §5) ---- */

static void probe(void) {
    if (probes >= PROBES) {
        address = ADDR_READY;
        return;
    }
    put16(out + 8, nonce >> 16);
    put16(out + 10, nonce);
    send_link(node, 0, LINK_PROBE, 4);
    ++probes;
    probe_at = fnd_ticks() + PROBE_TICKS;
}

static void start_probe(void) {
    nonce = next_random();
    node = fixed_node >= 0 ? (uint32_t)fixed_node : next_random() % 0xFEFFu + 1u;
    address = ADDR_PROBING;
    probes = 0;
    probe();
}

static void collision(void) {
    if (fixed_node >= 0 || ++retries >= MAX_RETRIES) address = ADDR_CONFLICT;
    else start_probe();
}

static void acquire(void) {
    if (!enabled || !link || address != ADDR_IDLE) return;
    retries = 0;
    start_probe();
}

void cnet_soft_tick(void) {
    if (address == ADDR_PROBING && (int32_t)(fnd_ticks() - probe_at) >= 0) probe();
}

/* NETINFO: LINK, RSV, NET u16, NODE i32, SEED u32. */
void cnet_soft_netinfo(const uint8_t *p) {
    uint32_t up = p[0] != 0, net = be16(p + 2);
    int32_t wanted = (int32_t)(be16(p + 4) << 16 | be16(p + 6));
    if (wanted < 1 || wanted > 0xFFFE) wanted = -1;
    if (!up || net != network || wanted != fixed_node) address = ADDR_IDLE;
    link = up;
    network = net;
    fixed_node = wanted;
    seed = (be16(p + 8) << 16 | be16(p + 10)) | 1u;
    acquire();
}

void cnet_soft_link_down(void) {
    link = 0;
    address = ADDR_IDLE;
}

/* ---- receiving ---- */

static void drop_queue(uint32_t h) {
    for (; sockets[h].count; --sockets[h].count) {
        buffer_used[sockets[h].queue[sockets[h].head]] = 0;
        sockets[h].head = (uint8_t)((sockets[h].head + 1u) % QUEUE);
    }
}

static void deliver(uint32_t socket, const struct cnet_datagram *info, const uint8_t *payload) {
    for (uint32_t h = 0; h < HANDLES; ++h) {
        if (!sockets[h].open || sockets[h].socket != socket) continue;
        if (sockets[h].count == QUEUE) return;
        uint32_t b = 0;
        while (b < BUFFERS && buffer_used[b]) ++b;
        if (b == BUFFERS) return;
        buffer_used[b] = 1;
        struct cnet_datagram *d = &buffers[b];
        d->net = info->net, d->node = info->node, d->socket = info->socket;
        d->proto = info->proto, d->flags = info->flags, d->len = info->len;
        for (uint32_t i = 0; i < info->len; ++i) d->data[i] = payload[i];
        sockets[h].queue[(sockets[h].head + sockets[h].count) % QUEUE] = (uint8_t)b;
        ++sockets[h].count;
        return;
    }
}

static uint32_t send_datagram(uint32_t dst_net, uint32_t dst_node, uint32_t dst_socket,
                              uint32_t src_socket, uint32_t proto, const uint8_t *data, uint32_t len);

static void datagram(const uint8_t *d, uint32_t len, uint32_t broadcast) {
    if (len < 16u || d[0] >> 4 != 1u || be16(d + 2) != len - 16u || len - 16u > FND_CNET_MTU) return;
    if (datagram_crc(d, len) != be16(d + 4)) return;
    uint32_t dst_net = be16(d + 6), dst_node = be16(d + 8);
    if ((dst_net && dst_net != network) || (dst_node != node && dst_node != FND_CNET_BROADCAST_NODE)) return;
    struct cnet_datagram info;
    info.net = (uint16_t)be16(d + 10);
    info.node = (uint16_t)be16(d + 12);
    info.socket = d[15];
    info.proto = d[1];
    info.flags = broadcast ? FND_CNET_BROADCAST : 0;
    info.len = (uint16_t)(len - 16u);
    if (d[14] == FND_CNET_ECHO_SOCKET) { /* §4.3 */
        if (info.proto == FND_CNET_PROTO_ECHO && info.len && d[16] == 1u) {
            static uint8_t echo[FND_CNET_MTU];
            for (uint32_t i = 0; i < info.len; ++i) echo[i] = d[16u + i];
            echo[0] = 2;
            send_datagram(info.net, info.node, info.socket, FND_CNET_ECHO_SOCKET, info.proto, echo, info.len);
        }
        return;
    }
    deliver(d[14], &info, d + 16);
}

void cnet_soft_receive(const uint8_t *f, uint32_t len) {
    if (!enabled || !link || len < 8u || be16(f + 6) != len - 8u) return;
    uint32_t dst = be16(f), type = f[4];
    if (type == LINK_PROBE && len == 12u) {
        uint32_t other = be16(f + 8) << 16 | be16(f + 10);
        if (address == ADDR_READY && dst == node) send_link(node, node, LINK_IN_USE, 0);
        else if (address == ADDR_PROBING && dst == node && other != nonce) collision();
    } else if (type == LINK_IN_USE) {
        if (address == ADDR_PROBING && dst == node) collision();
    } else if (type == LINK_DATAGRAM && address == ADDR_READY) {
        if (dst == node || dst == FND_CNET_BROADCAST_NODE)
            datagram(f + 8, len - 8u, dst == FND_CNET_BROADCAST_NODE);
    }
}

/* ---- sockets ---- */

static uint32_t send_datagram(uint32_t dst_net, uint32_t dst_node, uint32_t dst_socket,
                              uint32_t src_socket, uint32_t proto, const uint8_t *data, uint32_t len) {
    if (!link) return 7; /* NO_LINK */
    if (address != ADDR_READY) return 6; /* NO_ADDR */
    if (!dst_node || dst_net == 0xFFFFu || !dst_socket || dst_socket == 0xFFu) return 5; /* BAD_DEST */
    if (dst_net && dst_net != network) return 9; /* NO_ROUTE */
    uint8_t *d = out + 8;
    d[0] = 0x10;
    d[1] = (uint8_t)proto;
    put16(d + 2, len);
    put16(d + 4, 0);
    put16(d + 6, dst_net);
    put16(d + 8, dst_node);
    put16(d + 10, network);
    put16(d + 12, node);
    d[14] = (uint8_t)dst_socket;
    d[15] = (uint8_t)src_socket;
    for (uint32_t i = 0; i < len; ++i) d[16u + i] = data[i];
    put16(d + 4, datagram_crc(d, 16u + len));
    uint32_t local = dst_node == node;
    if (!local && send_link(dst_node, node, LINK_DATAGRAM, 16u + len)) return 8; /* DROPPED */
    /* A node receives its own address and its own broadcasts. */
    if (local || dst_node == FND_CNET_BROADCAST_NODE)
        datagram(d, 16u + len, dst_node == FND_CNET_BROADCAST_NODE);
    return 0;
}

void cnet_soft_enable(void) {
    enabled = 1;
    acquire();
}

uint32_t cnet_soft_status(void) {
    return (link ? FND_CNET_LINK : 0u) | (address == ADDR_PROBING ? FND_CNET_PROBING : 0u) |
           (address == ADDR_READY ? FND_CNET_READY : 0u) | (address == ADDR_CONFLICT ? FND_CNET_CONFLICT : 0u);
}

uint32_t cnet_soft_net(void) { return network; }
uint32_t cnet_soft_node(void) { return address == ADDR_READY ? node : 0u; }
uint32_t cnet_soft_state(uint32_t h) { return sockets[h].open; }
uint32_t cnet_soft_socket(uint32_t h) { return sockets[h].socket; }

static int socket_in_use(uint32_t socket) {
    for (uint32_t h = 0; h < HANDLES; ++h)
        if (sockets[h].open && sockets[h].socket == socket) return 1;
    return 0;
}

uint32_t cnet_soft_bind(uint32_t h, uint32_t socket) {
    if (!socket) {
        for (socket = 128; socket <= 254u && socket_in_use(socket); ++socket) {}
        if (socket > 254u) return 3; /* NO_SOCKET */
    } else if (socket == FND_CNET_ECHO_SOCKET || socket == 255u || socket_in_use(socket)) {
        return 2; /* IN_USE */
    }
    sockets[h].open = 1;
    sockets[h].socket = (uint8_t)socket;
    sockets[h].head = sockets[h].count = 0;
    return 0;
}

void cnet_soft_close(uint32_t h) {
    drop_queue(h);
    sockets[h].open = 0;
}

uint32_t cnet_soft_send(uint32_t h, uint32_t dst_net, uint32_t dst_node, uint32_t dst_socket,
                        uint32_t proto, const uint8_t *data, uint32_t len) {
    return send_datagram(dst_net, dst_node, dst_socket, sockets[h].socket, proto, data, len);
}

const struct cnet_datagram *cnet_soft_peek(uint32_t h) {
    return sockets[h].count ? &buffers[sockets[h].queue[sockets[h].head]] : 0;
}

void cnet_soft_pop(uint32_t h) {
    if (!sockets[h].count) return;
    buffer_used[sockets[h].queue[sockets[h].head]] = 0;
    sockets[h].head = (uint8_t)((sockets[h].head + 1u) % QUEUE);
    --sockets[h].count;
}
