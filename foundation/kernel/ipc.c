#include <stddef.h>
/* Handles, IPC and service registration (doc/spec_Foundation.md §6, §8).
 *
 * A caller blocks in SEND until a receiver takes its request, then in REPLY
 * until the server answers its token. Data moves directly between the two
 * processes' memory; the kernel sees all RAM, so it copies with plain loads
 * and stores after checking both ranges (§5.4). Waiting threads are found by
 * scanning the thread table, which is small: the queue of a port is its
 * callers in SEND ordered by seq. */
#include "internal.h"
#include <foundation/fb.h>
#include <foundation/vpu.h>
#include <foundation/sgc.h>
#include <foundation/api.h>

#define MAX_PORTS 32u
#define MAX_CHANNELS 128u
#define MAX_SERVICES 32u /* §8.6 */
#define SERVICE_NAME_MAX 31u
#define LOOKUP_BADGE 0x80000000u
#define TOKEN_INDEX_BITS 8u
#define BINDABLE_IRQS 0x1FE1u /* §10.2: 0, 5..12 */

struct fnd_port {
    uint32_t used, refs;
    struct fnd_chan *gone_head, *gone_tail; /* CLIENT_GONE pending (§8.5) */
};

struct fnd_chan {
    uint32_t used, refs;
    struct fnd_port *port; /* NULL once the port is gone */
    uint32_t badge;
    struct fnd_chan *gone_next; /* on its port's pending list when refs = 0 */
    uint32_t kernel; /* 0: user, 1/2: fb factory/stream, 3/4: sgu, 5/6: sgc,
                      * 7/8: trng, 9/10: prng, 11/12: uart0, 13/14: cnet factory/stream */
};

static struct fnd_port ports[MAX_PORTS];
static struct fnd_chan channels[MAX_CHANNELS];
static struct {
    struct fnd_port *port;
    char name[SERVICE_NAME_MAX + 1u];
} services[MAX_SERVICES];
static uint32_t next_seq, next_lookup_badge;

/* One notification per IRQ, independent of caller queues and handle numbers.
 * The binding borrows the port: its final close must release the IRQ. */
static struct {
    struct fnd_proc *owner;
    struct fnd_port *port;
    uint32_t pending, delivered;
} irqs[16];
/* Bit n is set while irqs[n].pending: take_next runs on every receive, so it
 * must not scan the table when no IRQ waits. */
static uint32_t irq_pending_mask;

static void irq_set_pending(uint32_t irq, uint32_t pending) {
    irqs[irq].pending = pending;
    if (pending)
        irq_pending_mask |= 1u << irq;
    else
        irq_pending_mask &= ~(1u << irq);
}

static void irq_release(uint32_t irq) {
    FND_REG16(FND_IRQC_ENABLE) &= (uint16_t)~(1u << irq);
    FND_REG16(FND_IRQC_PENDING) = (uint16_t)(1u << irq);
    irqs[irq].owner = 0;
    irqs[irq].port = 0;
    irq_set_pending(irq, 0);
    irqs[irq].delivered = 0;
    if (irq == FND_IRQ_VSYNC)
        fb_vsync_refresh(); /* the kernel's frame counter, if a stream needs it */
}

void ipc_irq_proc_exited(struct fnd_proc *proc) {
    for (uint32_t irq = 0; irq < 16u; ++irq)
        if (irqs[irq].owner == proc)
            irq_release(irq);
}

/* A user struct of size bytes at addr: 4-byte aligned and inside regions
 * with perm. */
static int32_t user_struct(const struct fnd_proc *proc, uint32_t addr, uint32_t size, uint32_t perm) {
    if (addr & 3u)
        return FND_E_BAD_ARG;
    return proc_user_range_ok(proc, addr, size, perm) ? FND_OK : FND_E_ACCESS;
}

/* ---- objects and handles ---- */

static void obj_ref(uint32_t kind, void *object) {
    if (kind == FND_OBJ_PORT)
        ++((struct fnd_port *)object)->refs;
    else if (kind == FND_OBJ_CHANNEL)
        ++((struct fnd_chan *)object)->refs;
    else if (kind == FND_OBJ_THREAD)
        ++((struct fnd_thread *)object)->refs;
    else
        ++((struct fnd_proc *)object)->refs;
}

static struct fnd_thread *find_receiver(const struct fnd_port *port);
static void deliver_gone(struct fnd_thread *receiver, struct fnd_port *port);

static void port_destroy(struct fnd_port *port) {
    for (uint32_t irq = 0; irq < 16u; ++irq)
        if (irqs[irq].port == port)
            irq_release(irq);
    for (unsigned i = 0; i < FND_MAX_THREADS; ++i) {
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state == T_BLOCKED && t->port == port &&
            (t->reason == B_SEND || t->reason == B_REPLY || t->reason == B_RECV))
            sched_wake(t, t->reason == B_RECV ? FND_E_BAD_HANDLE : FND_E_PEER_GONE);
    }
    for (unsigned i = 0; i < MAX_CHANNELS; ++i) {
        struct fnd_chan *c = &channels[i];
        if (c->used && c->port == port) {
            c->port = 0;
            if (c->refs == 0)
                c->used = 0; /* a CLIENT_GONE nobody will read */
        }
    }
    for (unsigned i = 0; i < MAX_SERVICES; ++i) {
        if (services[i].port == port)
            services[i].port = 0;
    }
    port->used = 0;
}

static void chan_last_closed(struct fnd_chan *chan) {
    if (chan->kernel) {
        if (chan->kernel == 2u) fb_close();
        if (chan->kernel == 4u) sgu_close();
        if (chan->kernel == 6u) sgc_close();
        if (chan->kernel == KDEV_VPU) vpu_close();
        if (chan->kernel == KDEV_CNET) cnet_close(chan->badge);
        if (chan->kernel == KDEV_INPUT || chan->kernel == KDEV_CONINPUT) input_close(chan->kernel);
        if (chan->kernel == KDEV_CONSERIAL || chan->kernel == KDEV_SLINKFS) slink_dev_close(chan->kernel);
        chan->used = 0;
        return;
    }
    struct fnd_port *port = chan->port;
    if (!port) {
        chan->used = 0;
        return;
    }
    chan->gone_next = 0;
    if (port->gone_tail)
        port->gone_tail->gone_next = chan;
    else
        port->gone_head = chan;
    port->gone_tail = chan;
    struct fnd_thread *receiver = find_receiver(port);
    if (receiver) {
        deliver_gone(receiver, port);
        sched_wake(receiver, FND_OK);
    }
}

static void obj_unref(uint32_t kind, void *object) {
    if (kind == FND_OBJ_PORT) {
        struct fnd_port *port = object;
        if (--port->refs == 0)
            port_destroy(port);
    } else if (kind == FND_OBJ_CHANNEL) {
        struct fnd_chan *chan = object;
        if (--chan->refs == 0)
            chan_last_closed(chan);
    } else if (kind == FND_OBJ_THREAD) {
        --((struct fnd_thread *)object)->refs;
    } else {
        proc_release(object);
    }
}

int32_t handle_add(struct fnd_proc *proc, uint32_t kind, void *object) {
    for (uint32_t i = 0; i < FND_MAX_HANDLES; ++i) {
        if (proc->handles[i].kind == FND_OBJ_NONE) {
            proc->handles[i].kind = kind;
            proc->handles[i].object = object;
            obj_ref(kind, object);
            return (int32_t)(i + 1u);
        }
    }
    return FND_E_LIMIT;
}

/* Fork preserves handle numbers, including holes. THREAD handles are rejected
 * by proc_fork before reaching here; all other objects share their lifetime. */
void handle_clone(struct fnd_proc *from, struct fnd_proc *to) {
    for (uint32_t i = 0; i < FND_MAX_HANDLES; ++i) {
        to->handles[i] = from->handles[i];
        if (to->handles[i].kind != FND_OBJ_NONE)
            obj_ref(to->handles[i].kind, to->handles[i].object);
    }
}

uint32_t handle_free_count(const struct fnd_proc *proc) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < FND_MAX_HANDLES; ++i)
        n += proc->handles[i].kind == FND_OBJ_NONE;
    return n;
}

static struct fnd_handle_entry *entry(struct fnd_proc *proc, uint32_t h) {
    if (h == 0 || h > FND_MAX_HANDLES || proc->handles[h - 1u].kind == FND_OBJ_NONE)
        return 0;
    return &proc->handles[h - 1u];
}

int32_t sys_handle_close(struct fnd_proc *proc, uint32_t h) {
    struct fnd_handle_entry *e = entry(proc, h);
    if (!e)
        return FND_E_BAD_HANDLE;
    uint32_t kind = e->kind;
    void *object = e->object;
    e->kind = FND_OBJ_NONE;
    e->object = 0;
    obj_unref(kind, object);
    return FND_OK;
}

void handle_close_all(struct fnd_proc *proc) {
    for (uint32_t h = 1; h <= FND_MAX_HANDLES; ++h)
        sys_handle_close(proc, h);
}

int32_t handle_dup_into(struct fnd_proc *from, uint32_t h, struct fnd_proc *to) {
    struct fnd_handle_entry *e = entry(from, h);
    if (!e)
        return FND_E_BAD_HANDLE;
    if (e->kind == FND_OBJ_THREAD && from != to)
        return FND_E_ACCESS; /* a THREAD handle stays in its process */
    return handle_add(to, e->kind, e->object);
}

int32_t sys_handle_dup(struct fnd_proc *proc, uint32_t h) { return handle_dup_into(proc, h, proc); }

static int32_t irq_access(const struct fnd_proc *proc, uint32_t irq) {
    if (!(proc->caps & FND_CAP_IRQ))
        return FND_E_ACCESS;
    if (irq >= 16u)
        return FND_E_BAD_ARG;
    return ((1u << irq) & BINDABLE_IRQS) ? FND_OK : FND_E_ACCESS;
}

int32_t sys_irq_bind(struct fnd_proc *proc, uint32_t irq, uint32_t h) {
    int32_t status = irq_access(proc, irq);
    if (status != FND_OK)
        return status;
    struct fnd_handle_entry *e = entry(proc, h);
    if (!e || e->kind != FND_OBJ_PORT)
        return FND_E_BAD_HANDLE;
    if (irqs[irq].owner)
        return FND_E_BUSY;
    irqs[irq].owner = proc;
    irqs[irq].port = e->object;
    irq_set_pending(irq, 0);
    irqs[irq].delivered = 0;
    /* Keep any already latched edge, so binding cannot lose the first event. */
    FND_REG16(FND_IRQC_ENABLE) |= (uint16_t)(1u << irq);
    return FND_OK;
}

int32_t sys_irq_ack(struct fnd_proc *proc, uint32_t irq) {
    int32_t status = irq_access(proc, irq);
    if (status != FND_OK)
        return status;
    if (!irqs[irq].owner)
        return FND_E_NOT_FOUND;
    if (irqs[irq].owner != proc)
        return FND_E_ACCESS;
    if (!irqs[irq].delivered)
        return FND_E_BAD_ARG;
    irqs[irq].delivered = 0;
    FND_REG16(FND_IRQC_PENDING) = (uint16_t)(1u << irq);
    FND_REG16(FND_IRQC_ENABLE) |= (uint16_t)(1u << irq);
    return FND_OK;
}

/* Moves handle h of from into to (§8.4). Returns the new number. */
static int32_t handle_move(struct fnd_proc *from, uint32_t h, struct fnd_proc *to) {
    int32_t moved = handle_dup_into(from, h, to);
    if (moved > 0)
        sys_handle_close(from, h);
    return moved;
}

int32_t sys_port_create(struct fnd_proc *proc) {
    for (unsigned i = 0; i < MAX_PORTS; ++i) {
        struct fnd_port *port = &ports[i];
        if (port->used)
            continue;
        *port = (struct fnd_port){1u, 0, 0, 0};
        int32_t h = handle_add(proc, FND_OBJ_PORT, port);
        if (h < 0)
            port->used = 0;
        return h;
    }
    return FND_E_LIMIT;
}

static int32_t new_channel(struct fnd_proc *proc, struct fnd_port *port, uint32_t badge) {
    for (unsigned i = 0; i < MAX_CHANNELS; ++i) {
        struct fnd_chan *chan = &channels[i];
        if (chan->used)
            continue;
        *chan = (struct fnd_chan){1u, 0, port, badge, 0, 0};
        int32_t h = handle_add(proc, FND_OBJ_CHANNEL, chan);
        if (h < 0)
            chan->used = 0;
        return h;
    }
    return FND_E_LIMIT;
}

static int32_t kernel_channel(struct fnd_proc *proc, uint32_t kind) {
    int32_t h = new_channel(proc, 0, 0);
    if (h > 0) ((struct fnd_chan *)proc->handles[h - 1u].object)->kernel = kind;
    return h;
}

int32_t sys_chan_create(struct fnd_proc *proc, uint32_t h, uint32_t badge) {
    struct fnd_handle_entry *e = entry(proc, h);
    if (!e || e->kind != FND_OBJ_PORT)
        return FND_E_BAD_HANDLE;
    if (badge == 0 || badge > 0x7FFFFFFFu)
        return FND_E_BAD_ARG;
    return new_channel(proc, e->object, badge);
}

/* ---- calls ---- */

static struct fnd_thread *find_receiver(const struct fnd_port *port) {
    for (unsigned i = 0; i < FND_MAX_THREADS; ++i) {
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state == T_BLOCKED && t->reason == B_RECV && t->port == port)
            return t;
    }
    return 0;
}

/* Bit i: thread i may be blocked in B_SEND. Set where a thread blocks that way
 * and cleared lazily by next_caller, so a stale bit costs one check and an
 * empty mask lets the common receive skip the thread table. */
static uint32_t send_blocked;

static struct fnd_thread *next_caller(const struct fnd_port *port) {
    struct fnd_thread *best = 0;
    if (!send_blocked)
        return 0;
    uint32_t i = 0;
    for (uint32_t bits = send_blocked; bits; bits >>= 1, ++i) {
        if (!(bits & 1u))
            continue;
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state != T_BLOCKED || t->reason != B_SEND) {
            send_blocked &= ~(1u << i);
            continue;
        }
        if (t->port == port && (!best || (int32_t)(t->seq - best->seq) < 0))
            best = t;
    }
    return best;
}

static uint32_t token_of(const struct fnd_thread *t) {
    return (uint32_t)(t - fnd_threads + 1) | t->gen << TOKEN_INDEX_BITS;
}

/* Writes a received message into the fnd_recv at rcv of proc, the receiver. */
static void write_recv(const struct fnd_proc *proc, uint32_t rcv, const fnd_msg *msg, uint32_t token,
                       uint32_t badge, uint32_t reply_cap, uint32_t total) {
    /* Only data and cap are inputs we keep; timeout and reserved are not
     * touched, so read 8 bytes and write back the first 56 instead of 64 + 64. */
    fnd_recv r;
    mm_copy_from_user(&r.data, proc, rcv + (uint32_t)offsetof(fnd_recv, data), 2u * sizeof(uint32_t));
    r.msg = *msg;
    r.msg.buf = r.data;
    r.token = token;
    r.badge = badge;
    r.reply_cap = reply_cap;
    r.total = total;
    mm_copy_to_user(proc, rcv, &r, (uint32_t)offsetof(fnd_recv, timeout));
}

static void deliver_irq(struct fnd_thread *receiver, uint32_t irq) {
    fnd_msg msg = {FND_NOTIFY_IRQ, 0, irq, 0, 0, 0, 0, 0};
    write_recv(receiver->proc, receiver->rcv, &msg, 0, 0, 0, 0);
    irq_set_pending(irq, 0);
    irqs[irq].delivered = 1;
}

int ipc_irq_owned(uint32_t irq) { return irq < 16u && irqs[irq].owner; }

int ipc_irq_notify(uint32_t irq) {
    if (irq >= 16u || !irqs[irq].owner)
        return 0;
    FND_REG16(FND_IRQC_ENABLE) &= (uint16_t)~(1u << irq);
    if (!irqs[irq].pending && !irqs[irq].delivered) {
        irq_set_pending(irq, 1);
        struct fnd_thread *receiver = find_receiver(irqs[irq].port);
        if (receiver) {
            deliver_irq(receiver, irq);
            sched_wake(receiver, FND_OK);
        }
    }
    return 1;
}

static void deliver_gone(struct fnd_thread *receiver, struct fnd_port *port) {
    struct fnd_chan *chan = port->gone_head;
    port->gone_head = chan->gone_next;
    if (!port->gone_head)
        port->gone_tail = 0;
    fnd_msg msg = {FND_NOTIFY_CLIENT_GONE, 0, 0, 0, 0, 0, 0, 0};
    write_recv(receiver->proc, receiver->rcv, &msg, 0, chan->badge, 0, 0);
    chan->used = 0;
}

/* Hands caller's request to receiver, which is in sys_ipc_recv or blocked
 * in RECV. Returns 0, or an error for the caller (its handle could not be
 * transferred), which the caller is then woken with. */
static int32_t deliver_call(struct fnd_thread *receiver, struct fnd_thread *caller) {
    fnd_msg msg = caller->req;
    fnd_recv r;
    mm_copy_from_user(&r, receiver->proc, receiver->rcv, sizeof r);
    if (msg.flags & FND_MSG_XFER_HANDLE) {
        int32_t moved = handle_move(caller->proc, msg.a3, receiver->proc);
        if (moved < 0)
            return moved;
        msg.a3 = (uint32_t)moved;
    }
    uint32_t n = msg.len < r.cap ? msg.len : r.cap;
    mm_copy_user(receiver->proc, r.data, caller->proc, msg.buf, n);
    msg.len = n;
    write_recv(receiver->proc, receiver->rcv, &msg, token_of(caller), caller->badge, caller->rep_cap,
               caller->req.len);
    caller->reason = B_REPLY;
    caller->wait_proc = receiver->proc; /* the process that may answer */
    return FND_OK;
}

/* Gives receiver (blocked or not) the next item of port, if any. */
static int take_next(struct fnd_thread *receiver, struct fnd_port *port) {
    if (irq_pending_mask) {
        for (uint32_t irq = 0; irq < 16u; ++irq) {
            if (irqs[irq].port == port && irqs[irq].pending) {
                deliver_irq(receiver, irq);
                return 1;
            }
        }
    }
    if (port->gone_head) {
        deliver_gone(receiver, port);
        return 1;
    }
    struct fnd_thread *caller;
    while ((caller = next_caller(port)) != 0) {
        int32_t status = deliver_call(receiver, caller);
        if (status == FND_OK)
            return 1;
        sched_wake(caller, status);
    }
    return 0;
}

/* Validates a message and its data for sending. */
static int32_t read_msg(const struct fnd_proc *proc, uint32_t addr, fnd_msg *msg) {
    int32_t status = user_struct(proc, addr, sizeof *msg, CPT32_PERM_R);
    if (status != FND_OK)
        return status;
    mm_copy_from_user(msg, proc, addr, sizeof *msg);
    if (msg->flags & ~FND_MSG_XFER_HANDLE)
        return FND_E_BAD_ARG;
    if (msg->len > FND_IPC_MAX_DATA)
        return FND_E_LIMIT;
    if (!proc_user_range_ok(proc, msg->buf, msg->len, CPT32_PERM_R))
        return FND_E_ACCESS;
    return FND_OK;
}

int32_t sys_ipc_call(struct fnd_thread *thread, uint32_t ch, uint32_t req, uint32_t rep) {
    struct fnd_proc *proc = thread->proc;
    struct fnd_handle_entry *e = entry(proc, ch);
    if (!e || e->kind != FND_OBJ_CHANNEL)
        return FND_E_BAD_HANDLE;
    struct fnd_chan *chan = e->object;
    fnd_msg msg;
    int32_t status = read_msg(proc, req, &msg);
    if (status == FND_OK)
        status = user_struct(proc, rep, sizeof(fnd_msg), CPT32_PERM_R | CPT32_PERM_W);
    if (status != FND_OK)
        return status;
    fnd_msg r;
    mm_copy_from_user(&r, proc, rep, sizeof r);
    if (!proc_user_range_ok(proc, r.buf, r.len, CPT32_PERM_W))
        return FND_E_ACCESS;
    if ((msg.flags & FND_MSG_XFER_HANDLE) && !entry(proc, msg.a3))
        return FND_E_BAD_HANDLE;
    if (chan->kernel) {
        if (msg.flags) return FND_E_BAD_ARG; /* kernel devices accept no handles */
        uint32_t cap = r.len;
        r = (fnd_msg){0, 0, 0, 0, 0, 0, r.buf, 0};
        if (chan->kernel & 1u) {
            /* Directory channels (dev.*) only open; each driver has one stream kind. */
            uint32_t kind = chan->kernel + 1u;
            status = FND_E_UNSUPPORTED;
            if (msg.op == FND_DEV_OPEN)
                status = kind >= KDEV_CONSERIAL ? slink_dev_open(kind, proc, msg.a0) : kind == KDEV_CNET ? cnet_open(msg.a0) : kind == KDEV_VPU ? vpu_open(msg.a0) : kind >= KDEV_INPUT ? input_open(kind, proc, msg.a0) : kind >= KDEV_TRNG ? pec_open(kind, msg.a0) : kind == 4u ? sgu_open(msg.a0) : kind == 6u ? sgc_open(msg.a0) : fb_open(msg.a0);
            if (status == FND_OK) {
                int32_t h = kernel_channel(proc, kind);
                if (h < 0) {
                    if (kind >= KDEV_CONSERIAL) slink_dev_close(kind); else if (kind == 4u) sgu_close(); else if (kind == 6u) sgc_close(); else if (kind == KDEV_VPU) vpu_close(); else if (kind == 2u) fb_close(); else if (kind >= KDEV_INPUT) input_close(kind);
                    status = h;
                } else {
                    ((struct fnd_chan *)proc->handles[h - 1u].object)->badge = msg.a0;
                    r.flags = FND_MSG_XFER_HANDLE;
                    r.a3 = (uint32_t)h;
                }
            }
        } else if (chan->kernel == KDEV_CNET) {
            status = cnet_call(proc, &chan->badge, &msg, &r, cap);
            if (status == CNET_PARK) {
                thread->req = msg;
                thread->req.a3 = chan->badge; /* saved stream rights and socket */
                thread->badge = chan->kernel;
                thread->rep = rep;
                thread->rep_buf = r.buf;
                thread->rep_cap = cap;
                sched_block(thread, B_PEC_READ, FND_FOREVER);
                return FND_OK;
            }
        } else {
            status = chan->kernel >= KDEV_CONSERIAL ? slink_dev_call(proc, chan->kernel, &msg, &r, cap) :
                chan->kernel == KDEV_VPU ? vpu_call(proc, &msg, &r, cap) :
                chan->kernel >= KDEV_INPUT ? input_call(proc, chan->kernel, &msg, &r, cap) :
                chan->kernel >= KDEV_TRNG ? pec_call(proc, chan->kernel, chan->badge, &msg, &r, cap) :
                chan->kernel == 4u ? sgu_call(proc, &msg, &r, cap) :
                chan->kernel == 6u ? sgc_call(proc, &msg, &r, cap) : fb_call(proc, &msg, &r, cap);
        }
        int vsync_wait = chan->kernel == 2u && msg.op == FND_FB_WAIT_VSYNC && msg.a1 != 0;
        /* Waits for the VPU or SGC to go idle (WAIT_IDLE and the buffer flips). */
        int vpu_wait = ((chan->kernel == KDEV_VPU && (msg.op == FND_VPU_WAIT_IDLE || msg.op == FND_VPU_FLIP)) ||
                        (chan->kernel == 6u && msg.op == FND_SGC_FLIP)) && msg.a1 != 0;
        if (status == FND_E_WOULD_BLOCK && ((chan->kernel >= KDEV_TRNG && chan->kernel <= KDEV_UART0) || chan->kernel == KDEV_SLINKFS || vsync_wait || vpu_wait)) {
            thread->req = msg;
            thread->req.a3 = chan->badge; /* saved stream rights */
            thread->badge = chan->kernel;
            thread->rep = rep;
            thread->rep_buf = r.buf;
            thread->rep_cap = cap;
            sched_block(thread, B_PEC_READ, vsync_wait || vpu_wait ? msg.a1 : FND_FOREVER);
            return FND_OK;
        }
        r.op = (uint32_t)status;
        mm_copy_to_user(proc, rep, &r, sizeof r);
        return FND_OK;
    }
    if (!chan->port)
        return FND_E_PEER_GONE;
    thread->req = msg;
    thread->rep = rep;
    thread->rep_buf = r.buf;
    thread->rep_cap = r.len;
    thread->port = chan->port;
    thread->badge = chan->badge;
    thread->seq = ++next_seq;
    ++thread->gen;
    sched_block(thread, B_SEND, FND_FOREVER);
    send_blocked |= 1u << (uint32_t)(thread - fnd_threads);
    struct fnd_thread *receiver = find_receiver(chan->port);
    if (receiver && take_next(receiver, chan->port))
        sched_wake(receiver, FND_OK);
    return FND_OK; /* the result comes with the reply */
}

int32_t sys_ipc_recv(struct fnd_thread *thread, uint32_t h, uint32_t rcv) {
    struct fnd_proc *proc = thread->proc;
    struct fnd_handle_entry *e = entry(proc, h);
    if (!e || e->kind != FND_OBJ_PORT)
        return FND_E_BAD_HANDLE;
    int32_t status = user_struct(proc, rcv, sizeof(fnd_recv), CPT32_PERM_R | CPT32_PERM_W);
    if (status != FND_OK)
        return status;
    fnd_recv r;
    mm_copy_from_user(&r, proc, rcv, sizeof r);
    if (r.reserved)
        return FND_E_BAD_ARG;
    if (!proc_user_range_ok(proc, r.data, r.cap, CPT32_PERM_W))
        return FND_E_ACCESS;
    thread->rcv = rcv;
    if (take_next(thread, e->object))
        return FND_OK;
    if (r.timeout == 0)
        return FND_E_WOULD_BLOCK;
    thread->port = e->object;
    sched_block(thread, B_RECV, r.timeout);
    return FND_OK;
}

static struct fnd_thread *token_caller(const struct fnd_proc *proc, uint32_t token) {
    uint32_t index = token & ((1u << TOKEN_INDEX_BITS) - 1u);
    if (index == 0 || index > FND_MAX_THREADS)
        return 0;
    struct fnd_thread *t = &fnd_threads[index - 1u];
    if (t->state != T_BLOCKED || t->reason != B_REPLY || t->wait_proc != proc ||
        (t->gen & (0xFFFFFFFFu >> TOKEN_INDEX_BITS)) != token >> TOKEN_INDEX_BITS)
        return 0;
    return t;
}

int32_t sys_ipc_reply(struct fnd_thread *thread, uint32_t token, uint32_t addr) {
    struct fnd_proc *proc = thread->proc;
    fnd_msg msg;
    int32_t status = read_msg(proc, addr, &msg);
    if (status != FND_OK)
        return status;
    if ((msg.flags & FND_MSG_XFER_HANDLE) && !entry(proc, msg.a3))
        return FND_E_BAD_HANDLE;
    struct fnd_thread *caller = token_caller(proc, token);
    if (!caller)
        return FND_E_PEER_GONE;
    if (msg.len > caller->rep_cap)
        return FND_E_LIMIT; /* the token stays valid (§8.2) */
    if (msg.flags & FND_MSG_XFER_HANDLE) {
        int32_t moved = handle_move(proc, msg.a3, caller->proc);
        if (moved < 0)
            return moved;
        msg.a3 = (uint32_t)moved;
    }
    mm_copy_user(caller->proc, caller->rep_buf, proc, msg.buf, msg.len);
    msg.buf = caller->rep_buf;
    mm_copy_to_user(caller->proc, caller->rep, &msg, sizeof msg);
    sched_wake(caller, FND_OK);
    return FND_OK;
}

int32_t sys_ipc_reply_recv(struct fnd_thread *thread, uint32_t token, uint32_t msg, uint32_t port,
                           uint32_t rcv) {
    int32_t status = sys_ipc_reply(thread, token, msg);
    if (status < 0 && status != FND_E_PEER_GONE)
        return status;
    return sys_ipc_recv(thread, port, rcv);
}

void ipc_timed_out(struct fnd_thread *thread) {
    sched_wake(thread, thread->reason == B_SLEEP ? FND_OK : FND_E_TIMEOUT);
}

/* ---- services (§8.6) ---- */

/* Copies a NUL-terminated service name from user memory and checks
 * [a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)*. */
static int32_t read_name(const struct fnd_proc *proc, uint32_t addr, char name[SERVICE_NAME_MAX + 1u]) {
    for (uint32_t i = 0;; ++i) {
        if (i > SERVICE_NAME_MAX)
            return FND_E_BAD_ARG;
        if (!proc_user_range_ok(proc, addr + i, 1u, CPT32_PERM_R))
            return FND_E_ACCESS;
        char c = (char)mm_read8(proc, addr + i);
        name[i] = c;
        if (c == 0)
            break;
    }
    int start = 1;
    for (uint32_t i = 0; name[i]; ++i) {
        char c = name[i];
        int lower = c >= 'a' && c <= 'z';
        if (start ? !lower : !(lower || (c >= '0' && c <= '9') || c == '_' || c == '.'))
            return FND_E_BAD_ARG;
        if (c == '.' && name[i + 1u] == 0)
            return FND_E_BAD_ARG;
        start = c == '.';
    }
    return name[0] ? FND_OK : FND_E_BAD_ARG;
}

static int name_equal(const char *a, const char *b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

int32_t sys_svc_register(struct fnd_proc *proc, uint32_t name_addr, uint32_t h) {
    char name[SERVICE_NAME_MAX + 1u];
    if (!(proc->caps & FND_CAP_SVC))
        return FND_E_ACCESS;
    int32_t status = read_name(proc, name_addr, name);
    if (status != FND_OK)
        return status;
    if (name_equal(name, "dev.fb0")) return FND_E_EXISTS;
    if (name_equal(name, "dev.sgu")) return FND_E_EXISTS;
    if (name_equal(name, "dev.trng")) return FND_E_EXISTS;
    if (name_equal(name, "dev.prng")) return FND_E_EXISTS;
    if (name_equal(name, "dev.uart0")) return FND_E_EXISTS;
    if (name_equal(name, "dev.sgc")) return FND_E_EXISTS;
    if (name_equal(name, "dev.vpu")) return FND_E_EXISTS;
    if (name_equal(name, "dev.input") || name_equal(name, "dev.coninput")) return FND_E_EXISTS;
    if (name_equal(name, "dev.cnet")) return FND_E_EXISTS;
    if (name_equal(name, "dev.conserial") || name_equal(name, "dev.slinkfs")) return FND_E_EXISTS;
    struct fnd_handle_entry *e = entry(proc, h);
    if (!e || e->kind != FND_OBJ_PORT)
        return FND_E_BAD_HANDLE;
    int free_slot = -1;
    for (unsigned i = 0; i < MAX_SERVICES; ++i) {
        if (!services[i].port) {
            if (free_slot < 0)
                free_slot = (int)i;
        } else if (name_equal(services[i].name, name)) {
            return FND_E_EXISTS;
        }
    }
    if (free_slot < 0)
        return FND_E_LIMIT;
    for (unsigned i = 0; i <= SERVICE_NAME_MAX; ++i)
        services[free_slot].name[i] = name[i];
    services[free_slot].port = e->object;
    return FND_OK;
}

int32_t sys_svc_lookup(struct fnd_proc *proc, uint32_t name_addr) {
    char name[SERVICE_NAME_MAX + 1u];
    int32_t status = read_name(proc, name_addr, name);
    if (status != FND_OK)
        return status;
#ifdef FND_PLATFORM_TANG
    /* The Tang SoC has the INDEX8 bitmap VDP, two SGUs and a small PCM RAM (BMC PCMRAM_SIZE);
     * the SGC, TRNG and PRNG are absent. */
    if (name_equal(name, "dev.fb0")) return kernel_channel(proc, 1u);
    if (name_equal(name, "dev.sgu")) return kernel_channel(proc, 3u);
    if (name_equal(name, "dev.sgc") || name_equal(name, "dev.vpu") ||
        name_equal(name, "dev.trng") || name_equal(name, "dev.prng")) return FND_E_UNSUPPORTED;
#else
    if (name_equal(name, "dev.fb0")) return kernel_channel(proc, 1u);
    if (name_equal(name, "dev.sgu")) return kernel_channel(proc, 3u);
    if (name_equal(name, "dev.trng")) return kernel_channel(proc, KDEV_TRNG - 1u);
    if (name_equal(name, "dev.prng")) return kernel_channel(proc, KDEV_PRNG - 1u);
#endif
    if (name_equal(name, "dev.cnet")) return kernel_channel(proc, KDEV_CNET - 1u);
    if (name_equal(name, "dev.conserial")) return kernel_channel(proc, KDEV_CONSERIAL - 1u);
    if (name_equal(name, "dev.slinkfs")) return kernel_channel(proc, KDEV_SLINKFS - 1u);
    if (name_equal(name, "dev.uart0")) return kernel_channel(proc, KDEV_UART0 - 1u);
    if (name_equal(name, "dev.sgc")) return kernel_channel(proc, 5u);
    if (name_equal(name, "dev.vpu")) return kernel_channel(proc, KDEV_VPU - 1u);
    if (name_equal(name, "dev.input")) return kernel_channel(proc, KDEV_INPUT - 1u);
    if (name_equal(name, "dev.coninput")) return kernel_channel(proc, KDEV_CONINPUT - 1u);
    for (unsigned i = 0; i < MAX_SERVICES; ++i) {
        if (services[i].port && name_equal(services[i].name, name)) {
            next_lookup_badge = (next_lookup_badge + 1u) & 0x7FFFFFFFu;
            return new_channel(proc, services[i].port, LOOKUP_BADGE | next_lookup_badge);
        }
    }
    return FND_E_NOT_FOUND;
}

/* ---- processes ---- */

static struct fnd_proc *process_handle(struct fnd_proc *proc, uint32_t h) {
    struct fnd_handle_entry *e = entry(proc, h);
    return e && e->kind == FND_OBJ_PROCESS ? e->object : 0;
}

/* sys_info sel 5: the pid behind a PROCESS handle, or a negative error. */
int32_t ipc_process_handle_pid(struct fnd_proc *proc, uint32_t h) {
    struct fnd_proc *target = process_handle(proc, h);
    return target ? (int32_t)target->pid : FND_E_BAD_HANDLE;
}

int32_t sys_wait(struct fnd_thread *thread, uint32_t h, uint32_t timeout, uint32_t code_ptr) {
    struct fnd_proc *target = process_handle(thread->proc, h);
    struct fnd_handle_entry *e = entry(thread->proc, h);
    struct fnd_thread *target_thread = e && e->kind == FND_OBJ_THREAD ? e->object : 0;
    if (!target && !target_thread)
        return FND_E_BAD_HANDLE;
    if (target_thread == thread)
        return FND_E_BAD_ARG; /* a thread cannot wait for itself */
    if (code_ptr) {
        int32_t status = user_struct(thread->proc, code_ptr, 4u, CPT32_PERM_W);
        if (status != FND_OK)
            return status;
    }
    int ended = target_thread ? (target_thread->state == T_DEAD || target_thread->state == T_FREE)
                              : target->state != FND_PROC_LIVE;
    if (ended) {
        if (code_ptr)
            mm_write32(thread->proc, code_ptr,
                       (uint32_t)(target_thread ? target_thread->exit_code : target->exit_code));
        return FND_OK;
    }
    if (timeout == 0)
        return FND_E_WOULD_BLOCK;
    thread->wait_proc = target;
    thread->wait_thread = target_thread;
    thread->code_ptr = code_ptr;
    sched_block(thread, B_WAIT, timeout);
    return FND_OK;
}

void ipc_proc_exited(struct fnd_proc *proc) {
    for (unsigned i = 0; i < FND_MAX_THREADS; ++i) {
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state == T_BLOCKED && t->reason == B_WAIT && t->wait_proc == proc) {
            if (t->code_ptr)
                mm_write32(t->proc, t->code_ptr, (uint32_t)proc->exit_code);
            sched_wake(t, FND_OK);
        }
    }
}

int32_t sys_proc_kill(struct fnd_proc *proc, uint32_t h) {
    struct fnd_proc *target = process_handle(proc, h);
    if (!target)
        return FND_E_BAD_HANDLE;
    proc_exit(target, FND_E_KILLED, 0);
    return FND_OK;
}

/* ---- threads (§6, §7) ---- */

int32_t sys_thread_create(struct fnd_thread *caller, uint32_t entry_pc, uint32_t sp, uint32_t arg) {
    struct fnd_proc *proc = caller->proc;
    if ((entry_pc & 3u) || (sp & 7u))
        return FND_E_BAD_ARG;
    if (!proc_user_range_ok(proc, entry_pc, 4u, CPT32_PERM_X) ||
        !proc_user_range_ok(proc, sp, 8u, CPT32_PERM_R | CPT32_PERM_W))
        return FND_E_ACCESS;
    if (handle_free_count(proc) == 0)
        return FND_E_LIMIT;
    struct fnd_thread *thread = sched_alloc_thread();
    if (!thread)
        return FND_E_LIMIT;
    for (unsigned i = 0; i < 32u; ++i)
        thread->frame.r[i] = 0;
    thread->frame.r[1] = arg;
    thread->frame.r[28] = sp;
    thread->frame.r[30] = caller->frame.r[30]; /* UGP of the process */
    thread->frame.epc = entry_pc;
    thread->frame.status = CPT32_STATUS_PU | CPT32_STATUS_PIE;
    thread->priority = caller->priority;
    thread->proc = proc;
    thread->exit_code = 0;
    int32_t h = handle_add(proc, FND_OBJ_THREAD, thread);
    if (h < 0)
        return h;
    ++proc->threads;
    sched_make_ready(thread);
    return h;
}

/* The last thread of a process ends the process with the same code (§7). */
void sys_thread_exit(struct fnd_thread *thread, int32_t code) {
    struct fnd_proc *proc = thread->proc;
    if (proc->threads <= 1u) {
        proc_exit(proc, code, 0);
        return;
    }
    --proc->threads;
    thread->exit_code = code;
    thread->state = T_DEAD;
    for (unsigned i = 0; i < FND_MAX_THREADS; ++i) {
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state == T_BLOCKED && t->reason == B_WAIT && t->wait_thread == thread) {
            if (t->code_ptr)
                mm_write32(t->proc, t->code_ptr, (uint32_t)code);
            sched_wake(t, FND_OK);
        }
    }
}

/* Pending reads own their validated request, independent of channel handles.
 * Dead threads are skipped, so exit/kill cannot leave a borrowed buffer queued. */
void ipc_pec_poll(void) {
    for (unsigned i = 0; i < FND_MAX_THREADS; ++i) {
        struct fnd_thread *t = &fnd_threads[i];
        if (t->state != T_BLOCKED || t->reason != B_PEC_READ) continue;
        fnd_msg r = {0, 0, 0, 0, 0, 0, t->rep_buf, 0};
        int32_t status;
        if (t->badge == KDEV_CNET) {
            uint32_t badge = t->req.a3;
            status = cnet_call(t->proc, &badge, &t->req, &r, t->rep_cap);
            if (status == CNET_PARK) continue;
        } else if (t->badge == 2u) {
            status = fb_call(t->proc, &t->req, &r, t->rep_cap);
            if (status == FND_E_WOULD_BLOCK) continue;
        } else if (t->badge == KDEV_SLINKFS) {
            status = slink_dev_call(t->proc, KDEV_SLINKFS, &t->req, &r, t->rep_cap);
            if (status == FND_E_WOULD_BLOCK) continue;
        } else if (t->badge == KDEV_VPU) {
            status = vpu_call(t->proc, &t->req, &r, t->rep_cap);
            if (status == FND_E_WOULD_BLOCK) continue;
        } else if (t->badge == 6u) {
            status = sgc_call(t->proc, &t->req, &r, t->rep_cap);
            if (status == FND_E_WOULD_BLOCK) continue;
        } else {
            status = pec_call(t->proc, t->badge, t->req.a3, &t->req, &r, t->rep_cap);
            if (status == FND_E_WOULD_BLOCK) continue;
        }
        r.op = (uint32_t)status;
        mm_copy_to_user(t->proc, t->rep, &r, sizeof r);
        sched_wake(t, FND_OK);
    }
}
