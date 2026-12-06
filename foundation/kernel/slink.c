/* The kernel owns the PeC UART (doc/spec_SLINK.md). In legacy mode it moves raw
 * bytes for the console, /dev/uart0 and debug_write; after the switch command
 * it speaks SLINK: framed channels with go-back-N and per-channel credit.
 * Input is drained on IRQ3 and, as a fallback, on every tick. Everything runs
 * with IRQs disabled. User data always passes through mm_copy_*. */
#include "internal.h"
#include <foundation/fnd.h>

#ifndef SLINK_READ8
#define SLINK_READ8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define SLINK_WRITE8(a, v) (*(volatile uint8_t *)(uintptr_t)(a) = (uint8_t)(v))
#endif
#define UART_DATA 0x80040000u
#define UART_STATUS 0x80040001u
#define UART_CONTROL 0x80040003u
#define UART_RX_DEPTH 0x8004000Cu

#define MTU 1056u
#define WIRE_MAX 1069u
#define SLOTS 8u
#define FILE_SLOTS 4u
#define CNET_SLOTS 4u
#define CNET_FRAME_MAX 1048u
#define NEEDED_DEPTH 4096u
#define POLL_LIMIT 8192u

enum { LEGACY, LISTEN, UP };
enum { T_DATA = 1, T_ACK, T_HELLO, T_HELLO_ACK, T_BYE, T_UDATA };
enum { CH_LINK, CH_CONSOLE, CH_LOG, CH_CNET, CH_MONITOR, CH_FILE, CH_AUX, CH_PERIPH };

/* Ticks (100 Hz). */
#define HELD_TICKS 5u
#define LISTEN_TICKS 200u
#define LOST_TICKS 500u
#define KEEPALIVE_TICKS 100u
/* A host that is already waiting is answered in the first ticks of a boot,
 * which can be before slinkfsd has run; FILE is offered for this long. */
#define FILE_BOOT_TICKS 100u
#define RTO_FIRST 10u
#define RTO_MAX 80u

static const uint8_t switch_command[12] = {0, 0x1B, '_', 's', 'l', 'i', 'n', 'k', '1', 0x1B, '\\', 0};
static const uint8_t switch_reply[15] = {0, 0x1B, '_', 's', 'l', 'i', 'n', 'k', '1', ';', 'o', 'k', 0x1B, '\\', 0};

struct ring { uint8_t *data; uint32_t size, head, count; };
static uint8_t con_rx_data[4096], con_tx_data[16384], aux_rx_data[4096], aux_tx_data[4096];
static struct ring con_rx = {con_rx_data, sizeof con_rx_data, 0, 0};
static struct ring con_tx = {con_tx_data, sizeof con_tx_data, 0, 0};
static struct ring aux_rx = {aux_rx_data, sizeof aux_rx_data, 0, 0};
static struct ring aux_tx = {aux_tx_data, sizeof aux_tx_data, 0, 0};

static uint32_t mode, depth;
static uint32_t held, held_at; /* matched bytes of the switch command (legacy) */
static uint8_t frame[WIRE_MAX + 3u];
static uint32_t frame_len, frame_bad;
static uint8_t raw[MTU + 6u]; /* header, payload and CRC being sent */

static struct slot { uint16_t chan, len; uint8_t data[MTU]; } slots[SLOTS];
static uint32_t slot_head, slot_count, inflight;
static uint32_t seq_base, expected, need_ack, peer_session, session, peer_rxbuf;
static uint32_t last_rx, last_tx, progress, retransmit_at, rto, listen_since, next_source;
/* Console and AUX credit: index 0 and 1. */
static uint32_t send_limit[2], sent[2], received[2], advertised[2];

static struct message { uint32_t len; uint8_t data[MTU]; } file_in[FILE_SLOTS], file_out[FILE_SLOTS];
static uint32_t file_in_head, file_in_count, file_out_head, file_out_count, file_open, file_reset;
static struct { uint32_t len; uint8_t data[CNET_FRAME_MAX]; } cnet_out[CNET_SLOTS];
static uint32_t cnet_head, cnet_count;
static uint32_t console_open;
static uint8_t log_line[128];
static uint32_t log_len;
static uint16_t crc_table[256];

/* ---- helpers ---- */

uint32_t slink_crc16(uint32_t crc, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i)
        crc = ((crc << 8) ^ crc_table[((crc >> 8) ^ data[i]) & 255u]) & 0xFFFFu;
    return crc;
}

static uint32_t ring_free(const struct ring *r) { return r->size - r->count; }

static void ring_put(struct ring *r, uint32_t byte) {
    if (r->count == r->size) return;
    r->data[(r->head + r->count) & (r->size - 1u)] = (uint8_t)byte;
    ++r->count;
}

static uint32_t ring_get(struct ring *r, uint8_t *out, uint32_t n) {
    if (n > r->count) n = r->count;
    for (uint32_t i = 0; i < n; ++i) out[i] = r->data[(r->head + i) & (r->size - 1u)];
    r->head = (r->head + n) & (r->size - 1u);
    r->count -= n;
    return n;
}

static void uart_put(uint32_t byte) { SLINK_WRITE8(UART_DATA, byte); }

static void uart_write(const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) uart_put(data[i]);
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* ---- sending ---- */

/* Frames raw[4 .. 4 + len) and writes 0, COBS(header, payload, CRC), 0. */
static void emit(uint32_t type, uint32_t chan, uint32_t seq, const uint8_t *payload, uint32_t len) {
    raw[0] = (uint8_t)(0x10u | type);
    raw[1] = (uint8_t)chan;
    raw[2] = (uint8_t)seq;
    raw[3] = (uint8_t)(type == T_HELLO ? 0 : expected);
    for (uint32_t i = 0; i < len; ++i) raw[4u + i] = payload[i];
    uint32_t crc = slink_crc16(0xFFFFu, raw, 4u + len);
    raw[4u + len] = (uint8_t)(crc >> 8);
    raw[5u + len] = (uint8_t)crc;
    uint32_t n = len + 6u, at = 0;
    uart_put(0);
    for (;;) {
        uint32_t run = 0;
        while (at + run < n && run < 254u && raw[at + run]) ++run;
        uart_put(run + 1u);
        uart_write(raw + at, run);
        at += run;
        if (at >= n) break;
        if (run < 254u) {
            ++at; /* the zero this block stands for */
            if (at >= n) {
                uart_put(1);
                break;
            }
        }
    }
    uart_put(0);
    last_tx = fnd_ticks();
}

static void send_ack(void) {
    uint8_t payload[8];
    for (uint32_t c = 0; c < 2u; ++c) {
        uint32_t limit = received[c] + ring_free(c ? &aux_rx : &con_rx);
        if ((int32_t)(limit - advertised[c]) > 0) advertised[c] = limit;
        put32(payload + 4u * c, advertised[c]);
    }
    need_ack = 0;
    emit(T_ACK, CH_LINK, 0, payload, 8);
}

/* Advance the credit once the reader has made worthwhile room. */
static void credit(uint32_t c) {
    const struct ring *r = c ? &aux_rx : &con_rx;
    if (mode != UP) return;
    uint32_t gain = received[c] + ring_free(r) - advertised[c];
    if ((int32_t)gain >= 1024 || ((int32_t)gain > 0 && !r->count)) send_ack();
}

/* Wire bytes of a frame with len payload bytes, rounded up. */
static uint32_t wire_size(uint32_t len) { return len + 6u + (len + 6u) / 254u + 1u + 2u; }

/* Fills the free slot from the next channel that has data. */
static int fill(struct slot *s) {
    for (uint32_t i = 0; i < 4u; ++i) {
        uint32_t source = (next_source + i) & 3u;
        uint32_t n = 0;
        if (source < 2u) {
            struct ring *r = source ? &aux_tx : &con_tx;
            int32_t room = (int32_t)(send_limit[source] - sent[source]);
            uint32_t prefix = source ? 0u : 1u; /* the console's type byte */
            if (!r->count || room <= (int32_t)prefix) continue;
            n = r->count < 1024u ? r->count : 1024u;
            if (n > (uint32_t)room - prefix) n = (uint32_t)room - prefix;
            s->data[0] = 0;
            ring_get(r, s->data + prefix, n);
            s->chan = source ? CH_AUX : CH_CONSOLE;
            n += prefix;
            sent[source] += n;
        } else if (source == 2u) {
            if (!cnet_count) continue;
            n = cnet_out[cnet_head].len + 1u;
            s->data[0] = 0;
            for (uint32_t k = 1; k < n; ++k) s->data[k] = cnet_out[cnet_head].data[k - 1u];
            s->chan = CH_CNET;
            cnet_head = (cnet_head + 1u) % CNET_SLOTS;
            --cnet_count;
        } else {
            if (!file_out_count) continue;
            n = file_out[file_out_head].len;
            for (uint32_t k = 0; k < n; ++k) s->data[k] = file_out[file_out_head].data[k];
            s->chan = CH_FILE;
            file_out_head = (file_out_head + 1u) % FILE_SLOTS;
            --file_out_count;
        }
        s->len = (uint16_t)n;
        next_source = (source + 1u) & 3u;
        return 1;
    }
    return 0;
}

static void pump(void) {
    while (mode == UP && slot_count < SLOTS) {
        /* The window: unacknowledged bytes stay below the peer's buffer. */
        if (slot_count && inflight + wire_size(MTU) > peer_rxbuf - 256u) return;
        struct slot *s = &slots[(slot_head + slot_count) % SLOTS];
        if (!fill(s)) return;
        if (!slot_count) {
            progress = fnd_ticks();
            rto = RTO_FIRST;
            retransmit_at = progress + rto;
        }
        inflight += wire_size(s->len);
        uint32_t seq = (seq_base + slot_count) & 255u;
        ++slot_count;
        emit(T_DATA, s->chan, seq, s->data, s->len);
    }
}

/* ---- link state ---- */

static void clear_link(void) {
    slot_head = slot_count = inflight = 0;
    seq_base = expected = need_ack = 0;
    peer_session = 0;
    for (uint32_t c = 0; c < 2u; ++c) {
        send_limit[c] = 1024u;
        sent[c] = received[c] = advertised[c] = 0;
    }
    con_tx.count = aux_tx.count = 0;
    cnet_count = file_in_count = file_out_count = 0;
    file_reset = 1;
}

static void link_dropped(void) {
    uint32_t was = mode;
    clear_link();
    if (was == UP) {
        cnet_soft_link_down();
        input_remote_reset();
    }
}

static void to_legacy(void) {
    link_dropped();
    mode = LEGACY;
    held = 0;
}

static void enter_slink(void) {
    link_dropped();
    uart_write(switch_reply, sizeof switch_reply);
    mode = LISTEN;
    listen_since = fnd_ticks();
    frame_len = frame_bad = 0;
}

static void send_hello_ack(void) {
    uint8_t p[16];
    uint32_t channels = 1u << CH_LINK | 1u << CH_CONSOLE | 1u << CH_LOG | 1u << CH_AUX | 1u << CH_PERIPH;
    if (!cnet_has_card()) channels |= 1u << CH_CNET;
    if (file_open || fnd_ticks() < FILE_BOOT_TICKS) channels |= 1u << CH_FILE;
    put32(p, session);
    put32(p + 4, peer_session);
    p[8] = 3; /* Foundation */
    p[9] = 0;
    p[10] = (uint8_t)(depth >> 8), p[11] = (uint8_t)depth;
    put32(p + 12, channels);
    emit(T_HELLO_ACK, CH_LINK, 0, p, 16);
}

static void hello(const uint8_t *p, uint32_t len) {
    if (len < 16u) return;
    uint32_t peer = get32(p), rxbuf = (uint32_t)p[10] << 8 | p[11];
    if (!peer || rxbuf < 1325u) return;
    if (!(mode == UP && peer == peer_session)) {
        link_dropped();
        mode = UP;
        peer_session = peer;
        peer_rxbuf = rxbuf;
        session = (session + fnd_ticks() * 2654435761u + peer) | 1u;
        last_rx = fnd_ticks();
    }
    send_hello_ack();
    send_ack(); /* the real credit, beyond the initial 1024 */
}

static void acked(uint32_t ack) {
    uint32_t count = (ack - seq_base) & 255u;
    if (!count || count > slot_count) return;
    for (uint32_t i = 0; i < count; ++i) {
        inflight -= wire_size(slots[slot_head].len);
        slot_head = (slot_head + 1u) % SLOTS;
    }
    slot_count -= count;
    seq_base = ack;
    progress = fnd_ticks();
    rto = RTO_FIRST;
    retransmit_at = progress + rto;
}

/* ---- receiving ---- */

/* 0 when the channel has no room yet: the frame is then not acknowledged. */
static int deliver(uint32_t chan, const uint8_t *p, uint32_t len) {
    if (chan == CH_CONSOLE) {
        if (len && p[0] == 0) {
            if (len - 1u > ring_free(&con_rx)) return 0;
            for (uint32_t i = 1; i < len; ++i) ring_put(&con_rx, p[i]);
        }
        received[0] += len;
    } else if (chan == CH_AUX) {
        if (len > ring_free(&aux_rx)) return 0;
        for (uint32_t i = 0; i < len; ++i) ring_put(&aux_rx, p[i]);
        received[1] += len;
    } else if (chan == CH_CNET) {
        if (len && p[0] == 0) cnet_soft_receive(p + 1, len - 1u);
        else if (len >= 13u && p[0] == 1) cnet_soft_netinfo(p + 1);
    } else if (chan == CH_FILE) {
        /* Not open yet: unacknowledged while booting, so the host resends. */
        if (!file_open) return fnd_ticks() >= FILE_BOOT_TICKS;
        if (file_in_count == FILE_SLOTS) return 0;
        struct message *m = &file_in[(file_in_head + file_in_count) % FILE_SLOTS];
        for (uint32_t i = 0; i < len; ++i) m->data[i] = p[i];
        m->len = len;
        ++file_in_count;
    } else if (chan == CH_PERIPH) {
        if (len == 13u && p[0] == 4u) /* TIME, rounded to the second */
            time_set(get32(p + 1), get32(p + 5) + (get32(p + 9) >= 500000000u));
        else
            input_remote(p, len);
    }
    return 1;
}

/* One chunk between two delimiters. */
static void chunk(void) {
    if (frame_len == 10u) {
        uint32_t i = 0;
        while (i < 10u && frame[i] == switch_command[i + 1u]) ++i;
        if (i == 10u) {
            enter_slink();
            return;
        }
    }
    uint32_t in = 0, out = 0; /* COBS in place: out never passes in */
    while (in < frame_len) {
        uint32_t code = frame[in++];
        if (!code || in + code - 1u > frame_len) return;
        for (uint32_t i = 1; i < code; ++i) frame[out++] = frame[in++];
        if (code != 255u && in < frame_len) frame[out++] = 0;
    }
    if (out < 6u || out > MTU + 6u || frame[0] >> 4 != 1u) return;
    if (slink_crc16(0xFFFFu, frame, out - 2u) != ((uint32_t)frame[out - 2u] << 8 | frame[out - 1u])) return;
    uint32_t type = frame[0] & 15u, chan = frame[1], seq = frame[2], ack = frame[3], len = out - 6u;
    const uint8_t *payload = frame + 4;
    last_rx = fnd_ticks();
    if (type == T_HELLO) {
        hello(payload, len);
    } else if (type == T_BYE) {
        to_legacy();
    } else if (mode == UP && (type == T_DATA || type == T_ACK)) {
        acked(ack);
        if (type == T_ACK && len >= 8u) {
            for (uint32_t c = 0; c < 2u; ++c) {
                uint32_t limit = get32(payload + 4u * c);
                if ((int32_t)(limit - send_limit[c]) > 0) send_limit[c] = limit;
            }
        } else if (type == T_DATA) {
            need_ack = 1;
            if (seq == expected && deliver(chan, payload, len)) expected = (expected + 1u) & 255u;
        }
    }
}

static void legacy_release(void) {
    for (uint32_t i = 0; i < held; ++i) ring_put(&con_rx, switch_command[i]);
    held = 0;
}

static void legacy_byte(uint32_t b) {
    if (held && b != switch_command[held]) legacy_release();
    if (b != switch_command[held]) {
        ring_put(&con_rx, b);
        return;
    }
    held_at = fnd_ticks();
    if (++held < sizeof switch_command) return;
    if (depth < NEEDED_DEPTH) legacy_release();
    else {
        held = 0;
        enter_slink();
    }
}

static int rx_wanted(void) {
    /* Legacy input has no flow control: leave bytes in the FIFO while the ring is full. */
    return (SLINK_READ8(UART_STATUS) & 2u) && (mode != LEGACY || ring_free(&con_rx) > sizeof switch_command);
}

int slink_rx_pending(void) { return rx_wanted(); }

void slink_poll(void) {
    for (uint32_t n = 0; n < POLL_LIMIT && rx_wanted(); ++n) {
        uint32_t b = SLINK_READ8(UART_DATA);
        if (mode == LEGACY) {
            legacy_byte(b);
        } else if (b == 0) {
            if (frame_len && !frame_bad) chunk();
            frame_len = frame_bad = 0;
            if (need_ack && mode == UP) send_ack();
        } else if (frame_len < WIRE_MAX) {
            frame[frame_len++] = (uint8_t)b;
        } else {
            frame_bad = 1;
        }
    }
    pump();
}

void slink_tick(void) {
    uint32_t now = fnd_ticks();
    slink_log_flush();
    if (mode == LEGACY) {
        if (held && now - held_at >= HELD_TICKS) legacy_release();
    } else if (mode == LISTEN) {
        if (now - listen_since >= LISTEN_TICKS) to_legacy();
    } else if (now - last_rx >= LOST_TICKS || (slot_count && now - progress >= LOST_TICKS)) {
        to_legacy();
    } else {
        if (slot_count && (int32_t)(now - retransmit_at) >= 0) {
            rto = rto * 2u < RTO_MAX ? rto * 2u : RTO_MAX;
            retransmit_at = now + rto;
            for (uint32_t i = 0; i < slot_count; ++i) {
                struct slot *s = &slots[(slot_head + i) % SLOTS];
                emit(T_DATA, s->chan, (seq_base + i) & 255u, s->data, s->len);
            }
        }
        if (need_ack || now - last_tx >= KEEPALIVE_TICKS) send_ack();
    }
    slink_poll();
}

void slink_init(void) {
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t crc = i << 8;
        for (uint32_t k = 0; k < 8u; ++k)
            crc = (crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) & 0xFFFFu : (crc << 1) & 0xFFFFu;
        crc_table[i] = (uint16_t)crc;
    }
    depth = (uint32_t)SLINK_READ8(UART_RX_DEPTH) << 8 | SLINK_READ8(UART_RX_DEPTH + 1u);
    SLINK_WRITE8(UART_CONTROL, SLINK_READ8(UART_CONTROL) | 2u); /* IRQ3 on received data */
}

int slink_up(void) { return mode == UP; }

/* ---- kernel log ---- */

static void log_send(const uint8_t *text, uint32_t len) {
    if (mode == LEGACY) {
        uart_write(text, len);
        return;
    }
    while (len) {
        uint32_t n = len < 512u ? len : 512u;
        emit(T_UDATA, CH_LOG, 0, text, n);
        text += n;
        len -= n;
    }
}

void slink_log_flush(void) {
    if (!log_len) return;
    uint32_t len = log_len;
    log_len = 0;
    log_send(log_line, len);
}

void slink_log(const uint8_t *text, uint32_t len) {
    slink_log_flush();
    log_send(text, len);
}

/* Single characters are framed by line; legacy output is immediate. */
void slink_log_putc(uint32_t c) {
    if (mode == LEGACY) {
        slink_log_flush();
        uart_put(c);
        return;
    }
    log_line[log_len++] = (uint8_t)c;
    if (c == '\n' || log_len == sizeof log_line) slink_log_flush();
}

/* ---- /dev/uart0 ---- */

/* Legacy mode shares the console's input; SLINK has its own AUX channel. */
uint32_t slink_uart0_read(uint8_t *out, uint32_t n) {
    slink_poll();
    if (mode == LEGACY) return ring_get(&con_rx, out, n);
    n = ring_get(&aux_rx, out, n);
    if (n) credit(1);
    return n;
}

int32_t slink_uart0_write(const uint8_t *data, uint32_t len) {
    if (mode == LEGACY) {
        uart_write(data, len);
    } else if (mode == UP) {
        if (len > ring_free(&aux_tx)) return FND_E_WOULD_BLOCK;
        for (uint32_t i = 0; i < len; ++i) ring_put(&aux_tx, data[i]);
        pump();
    }
    return (int32_t)len; /* no host yet: dropped */
}

/* ---- CNET ---- */

int slink_cnet_send(const uint8_t *data, uint32_t len) {
    if (mode != UP || cnet_count == CNET_SLOTS || len > CNET_FRAME_MAX) return -1;
    uint32_t at = (cnet_head + cnet_count) % CNET_SLOTS;
    for (uint32_t i = 0; i < len; ++i) cnet_out[at].data[i] = data[i];
    cnet_out[at].len = len;
    ++cnet_count;
    pump();
    return 0;
}

/* ---- dev.conserial (the console service) and dev.slinkfs (the file server) ---- */

int32_t slink_dev_open(uint32_t kind, struct fnd_proc *proc, uint32_t flags) {
    if (!(proc->caps & FND_CAP_SVC)) return FND_E_ACCESS;
    if (!flags || (flags & ~(FND_OPEN_READ | FND_OPEN_WRITE))) return FND_E_BAD_ARG;
    uint32_t *open = kind == KDEV_CONSERIAL ? &console_open : &file_open;
    if (*open) return FND_E_BUSY;
    *open = 1;
    if (kind == KDEV_SLINKFS) file_in_count = file_reset = 0;
    return FND_OK;
}

void slink_dev_close(uint32_t kind) {
    if (kind == KDEV_CONSERIAL) console_open = 0;
    else file_open = file_in_count = 0;
}

/* The console reads and writes without blocking: a0 of a write is the number
 * of bytes taken. A file server read blocks until a message arrives; it
 * returns a0 = 1 and no data when the session was lost. */
int32_t slink_dev_call(struct fnd_proc *proc, uint32_t kind, const fnd_msg *m, fnd_msg *r, uint32_t cap) {
    uint8_t bytes[MTU];
    if (m->op == FND_ST_READ) {
        if (kind == KDEV_CONSERIAL) {
            uint32_t n = cap < sizeof bytes ? cap : sizeof bytes;
            slink_poll();
            n = ring_get(&con_rx, bytes, n);
            if (n) credit(0);
            mm_copy_to_user(proc, r->buf, bytes, n);
            r->len = n;
            return FND_OK;
        }
        if (file_reset) {
            file_reset = 0;
            r->a0 = 1;
            return FND_OK;
        }
        if (!file_in_count) return FND_E_WOULD_BLOCK;
        struct message *msg = &file_in[file_in_head];
        if (msg->len > cap) return FND_E_LIMIT;
        mm_copy_to_user(proc, r->buf, msg->data, msg->len);
        r->len = msg->len;
        file_in_head = (file_in_head + 1u) % FILE_SLOTS;
        --file_in_count;
        return FND_OK;
    }
    if (m->op == FND_ST_WRITE) {
        if (kind == KDEV_SLINKFS) {
            if (m->len > MTU) return FND_E_LIMIT;
            if (mode == UP) {
                if (file_out_count == FILE_SLOTS) return FND_E_WOULD_BLOCK;
                struct message *msg = &file_out[(file_out_head + file_out_count) % FILE_SLOTS];
                mm_copy_from_user(msg->data, proc, m->buf, m->len);
                msg->len = m->len;
                ++file_out_count;
                pump();
            }
            r->a0 = m->len;
            return FND_OK;
        }
        uint32_t len = m->len < sizeof bytes ? m->len : sizeof bytes;
        if (mode == UP && len > ring_free(&con_tx)) len = ring_free(&con_tx);
        mm_copy_from_user(bytes, proc, m->buf, len);
        if (mode == LEGACY) uart_write(bytes, len);
        else if (mode == UP) {
            for (uint32_t i = 0; i < len; ++i) ring_put(&con_tx, bytes[i]);
            pump();
        }
        r->a0 = len;
        return FND_OK;
    }
    return m->op == FND_ST_SYNC ? FND_OK : FND_E_UNSUPPORTED;
}
