#ifndef FOUNDATION_KERNEL_INTERNAL_H
#define FOUNDATION_KERNEL_INTERNAL_H
#include <foundation/kernel.h>
#include "mm.h"

/* Thread states and BLOCKED reasons (doc/spec_Foundation.md §2). */
enum { T_FREE, T_READY, T_RUNNING, T_BLOCKED, T_DEAD };
enum { B_NONE, B_SEND, B_REPLY, B_RECV, B_SLEEP, B_WAIT, B_BLK_IO, B_PEC_READ };

struct fnd_thread {
    cpt32_ctx_frame frame; /* saved user context (continuation style) */
    uint32_t state;
    uint32_t reason;
    uint32_t timed;     /* BLOCKED with a wake-up tick */
    uint32_t wake_tick;
    uint32_t priority;
    uint32_t slice;     /* ticks left in the current time slice */
    struct fnd_proc *proc;
    struct fnd_thread *next; /* ready queue link */
    /* IPC (ipc.c). A caller in SEND waits in port's queue (ordered by seq)
     * and in REPLY holds token generation gen; a receiver in RECV waits on
     * port with its fnd_recv at rcv; a WAIT waits for wait_proc. */
    struct fnd_port *port;
    uint32_t seq, gen;
    uint32_t badge;
    fnd_msg req;          /* the request as sent */
    uint32_t rep;         /* caller's reply fnd_msg */
    uint32_t rep_buf, rep_cap;
    uint32_t rcv;         /* receiver's fnd_recv */
    struct fnd_proc *wait_proc;
    struct fnd_thread *wait_thread; /* a WAIT on a THREAD handle (wait_proc is 0) */
    uint32_t code_ptr;
    uint32_t refs;      /* THREAD handles: the slot is kept until they close */
    int32_t exit_code;  /* of a thread that ended with thread_exit */
};

/* sched.c */
extern struct fnd_thread *fnd_current;
struct fnd_thread *sched_alloc_thread(void);
void sched_make_ready(struct fnd_thread *thread);
void sched_timer_start(void);
void sched_timer_stop(void);
void sched_tick(void);
void sched_yield(void);
void sched_sleep(uint32_t ticks);
void sched_kill_proc(struct fnd_proc *proc);
void sched_wake(struct fnd_thread *thread, int32_t result);
void sched_block(struct fnd_thread *thread, uint32_t reason, uint32_t timeout);
extern struct fnd_thread fnd_threads[FND_MAX_THREADS];
int sched_proc_runnable(const struct fnd_proc *proc);
cpt32_ctx_frame *sched_next(void);
void sched_cpu_enter(void);
void sched_cpu_leave(void);
void sched_cpu_snapshot(uint32_t info[4]);
void sched_perf_snapshot(uint32_t info[16]);

/* proc.c */
void proc_exit(struct fnd_proc *proc, int32_t code, uint32_t fault_epc);
int32_t proc_fork(struct fnd_thread *thread);
int32_t proc_spawn(struct fnd_proc *caller, uint32_t spawn);
int32_t proc_startup(const struct fnd_proc *proc, uint32_t buf, uint32_t cap);
int32_t proc_mem_grow(struct fnd_proc *proc, uint32_t delta);
void proc_release(struct fnd_proc *proc); /* a PROCESS handle closed */
int32_t ipc_process_handle_pid(struct fnd_proc *proc, uint32_t h);
int32_t proc_sys_info(const struct fnd_proc *caller, uint32_t sel, uint32_t buf, uint32_t cap);

/* ipc.c: handles (§6), IPC (§8) and services (§8.6). */
int32_t handle_add(struct fnd_proc *proc, uint32_t kind, void *object);
void handle_clone(struct fnd_proc *from, struct fnd_proc *to);
void handle_close_all(struct fnd_proc *proc);
uint32_t handle_free_count(const struct fnd_proc *proc);
int32_t handle_dup_into(struct fnd_proc *from, uint32_t h, struct fnd_proc *to);
void ipc_proc_exited(struct fnd_proc *proc); /* wakes WAIT on it */
int32_t sys_irq_bind(struct fnd_proc *proc, uint32_t irq, uint32_t port);
int32_t sys_irq_ack(struct fnd_proc *proc, uint32_t irq);
int ipc_irq_notify(uint32_t irq); /* masks bound IRQ, leaves PENDING latched */
void ipc_irq_proc_exited(struct fnd_proc *proc);
/* Kernel channel kinds for PeC streams; the factory kind is stream - 1. */
enum { KDEV_TRNG = 8u, KDEV_PRNG = 10u, KDEV_UART0 = 12u, KDEV_CNET = 14u, KDEV_INPUT = 16u, KDEV_CONINPUT = 18u, KDEV_VPU = 20u, KDEV_CONSERIAL = 22u, KDEV_SLINKFS = 24u };
/* /dev/input (input.c) and the console's raw event feed dev.coninput: the kernel is the only reader of the PeC event FIFO. */
int32_t input_open(uint32_t kind, struct fnd_proc *proc, uint32_t flags);
void input_close(uint32_t kind);
int32_t input_call(struct fnd_proc *proc, uint32_t kind, const fnd_msg *req, fnd_msg *rep, uint32_t cap);
void input_poll(void);
void input_remote(const uint8_t *message, uint32_t len); /* SLINK PERIPH */
void input_remote_reset(void);
void time_set(uint32_t seconds_hi, uint32_t seconds_lo);
uint32_t fb_vsync_count(void);
void fb_vram_write(uint32_t address, const uint8_t *data, uint32_t n); /* absolute address; word accesses when aligned */
void fb_vsync_acquire(void), fb_vsync_release(void), fb_vsync_refresh(void);
int ipc_irq_owned(uint32_t irq);
void fb_vsync_irq(void);
/* /dev/cnet (cnet.c). CNET_PARK: an empty blocking receive, retried each tick. */
#define CNET_PARK 1
int32_t cnet_open(uint32_t flags);
void cnet_close(uint32_t badge);
int32_t cnet_call(struct fnd_proc *proc, uint32_t *badge, const fnd_msg *req, fnd_msg *rep,
                  uint32_t cap);
void ipc_pec_poll(void);
/* The UART and SLINK (slink.c, doc/spec_SLINK.md). */
void slink_init(void);
void slink_poll(void);      /* IRQ3 and tick */
void slink_tick(void);
int slink_rx_pending(void); /* the UART holds bytes slink_poll would take */
int slink_up(void);
uint32_t slink_crc16(uint32_t crc, const uint8_t *data, uint32_t len);
void slink_log(const uint8_t *text, uint32_t len);
void slink_log_putc(uint32_t c);
void slink_log_flush(void);
uint32_t slink_uart0_read(uint8_t *out, uint32_t n);
int32_t slink_uart0_write(const uint8_t *data, uint32_t len);
int slink_cnet_send(const uint8_t *frame, uint32_t len); /* -1: dropped */
int32_t slink_dev_open(uint32_t kind, struct fnd_proc *proc, uint32_t flags);
void slink_dev_close(uint32_t kind);
int32_t slink_dev_call(struct fnd_proc *proc, uint32_t kind, const fnd_msg *req, fnd_msg *rep,
                       uint32_t cap);
/* CNET without a card (cnet_soft.c); result codes are the card's. */
int cnet_has_card(void);
struct cnet_datagram {
    uint16_t net, node, len;
    uint8_t socket, proto, flags;
    uint8_t data[1024];
};
void cnet_soft_netinfo(const uint8_t *info);
void cnet_soft_receive(const uint8_t *frame, uint32_t len);
void cnet_soft_link_down(void);
void cnet_soft_tick(void);
void cnet_soft_enable(void);
uint32_t cnet_soft_status(void), cnet_soft_net(void), cnet_soft_node(void);
uint32_t cnet_soft_state(uint32_t handle), cnet_soft_socket(uint32_t handle);
uint32_t cnet_soft_bind(uint32_t handle, uint32_t socket);
void cnet_soft_close(uint32_t handle);
uint32_t cnet_soft_send(uint32_t handle, uint32_t net, uint32_t node, uint32_t socket,
                        uint32_t proto, const uint8_t *data, uint32_t len);
const struct cnet_datagram *cnet_soft_peek(uint32_t handle);
void cnet_soft_pop(uint32_t handle);
int32_t pec_open(uint32_t kind, uint32_t flags);
int32_t pec_call(struct fnd_proc *proc, uint32_t kind, uint32_t rights,
                 const fnd_msg *req, fnd_msg *rep, uint32_t cap);
void ipc_timed_out(struct fnd_thread *thread);
int32_t sys_handle_close(struct fnd_proc *proc, uint32_t h);
int32_t sys_handle_dup(struct fnd_proc *proc, uint32_t h);
int32_t sys_port_create(struct fnd_proc *proc);
int32_t sys_chan_create(struct fnd_proc *proc, uint32_t port, uint32_t badge);
int32_t sys_ipc_call(struct fnd_thread *thread, uint32_t ch, uint32_t req, uint32_t rep);
int32_t sys_ipc_recv(struct fnd_thread *thread, uint32_t port, uint32_t rcv);
int32_t sys_ipc_reply(struct fnd_thread *thread, uint32_t token, uint32_t msg);
int32_t sys_ipc_reply_recv(struct fnd_thread *thread, uint32_t token, uint32_t msg, uint32_t port,
                           uint32_t rcv);
int32_t sys_svc_register(struct fnd_proc *proc, uint32_t name, uint32_t port);
int32_t sys_svc_lookup(struct fnd_proc *proc, uint32_t name);
/* Kernel /dev/fb0 driver, called only by the kernel-channel dispatcher. */
int32_t fb_open(uint32_t flags);
int32_t sgu_open(uint32_t flags);
void sgu_close(void);
int32_t sgc_open(uint32_t flags);
void sgc_close(void);
int32_t sgc_call(struct fnd_proc *proc, const fnd_msg *req, fnd_msg *rep, uint32_t cap);
int32_t vpu_open(uint32_t flags);
void vpu_close(void);
int32_t vpu_call(struct fnd_proc *proc, const fnd_msg *req, fnd_msg *rep, uint32_t cap);
int32_t sgu_call(struct fnd_proc *proc, const fnd_msg *req, fnd_msg *rep, uint32_t cap);
void fb_close(void);
int32_t fb_call(struct fnd_proc *proc, const fnd_msg *req, fnd_msg *rep, uint32_t cap);
int32_t sys_wait(struct fnd_thread *thread, uint32_t h, uint32_t timeout, uint32_t code_ptr);
int32_t sys_proc_kill(struct fnd_proc *proc, uint32_t h);
int32_t sys_thread_create(struct fnd_thread *thread, uint32_t entry, uint32_t sp, uint32_t arg);
void sys_thread_exit(struct fnd_thread *thread, int32_t code);

/* MMIO (doc/spec_PeC.md, doc/spec_IRQC.md). */
#define FND_REG32(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define FND_REG16(address) (*(volatile uint16_t *)(uintptr_t)(address))
#define FND_IRQC_PENDING 0xFFFF0040u
#define FND_IRQC_ENABLE 0xFFFF0044u
#define FND_IRQ_VSYNC 0u
#define FND_IRQ_TIMER 4u
#define FND_IRQ_PEC 3u /* PeC input and UART RX (doc/spec_SLINK.md §11.2) */
#define FND_IRQ_IDC 2u

/* blk.c: blk_io (§10.4). */
int32_t sys_blk_io(struct fnd_thread *thread, uint32_t blk);
void blk_irq(void);
int blk_pending(void);
void blk_proc_exited(struct fnd_proc *proc);

#endif
