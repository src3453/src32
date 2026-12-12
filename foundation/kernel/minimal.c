/* Stands in for the drivers a minimal (single game) kernel leaves out
 * (doc/spec_Foundation_advge.md §13): boot/build.py --game links this file
 * instead of slink.c, cnet.c, cnet_soft.c, vpu.c and pec.c. Their devices
 * answer FND_E_UNSUPPORTED on open, so the other kernel files need no
 * conditionals; the console goes on without its serial line. */
#include "internal.h"

/* slink.c: no UART, no SLINK. Kernel messages are dropped. */
void slink_init(void) {}
void slink_poll(void) {}
void slink_tick(void) {}
int slink_rx_pending(void) { return 0; }
void slink_log(const uint8_t *text, uint32_t len) { (void)text; (void)len; }
void slink_log_putc(uint32_t c) { (void)c; }
int32_t slink_dev_open(uint32_t kind, struct fnd_proc *proc, uint32_t flags) {
    (void)kind; (void)proc; (void)flags;
    return FND_E_UNSUPPORTED;
}
void slink_dev_close(uint32_t kind) { (void)kind; }
int32_t slink_dev_call(struct fnd_proc *proc, uint32_t kind, const fnd_msg *req, fnd_msg *rep, uint32_t cap) {
    (void)proc; (void)kind; (void)req; (void)rep; (void)cap;
    return FND_E_UNSUPPORTED;
}

/* cnet.c, cnet_soft.c */
int32_t cnet_open(uint32_t flags) { (void)flags; return FND_E_UNSUPPORTED; }
void cnet_close(uint32_t badge) { (void)badge; }
int32_t cnet_call(struct fnd_proc *proc, uint32_t *badge, const fnd_msg *req, fnd_msg *rep, uint32_t cap) {
    (void)proc; (void)badge; (void)req; (void)rep; (void)cap;
    return FND_E_UNSUPPORTED;
}
void cnet_soft_tick(void) {}

/* vpu.c */
int32_t vpu_open(uint32_t flags) { (void)flags; return FND_E_UNSUPPORTED; }
void vpu_close(void) {}
int32_t vpu_call(struct fnd_proc *proc, const fnd_msg *req, fnd_msg *rep, uint32_t cap) {
    (void)proc; (void)req; (void)rep; (void)cap;
    return FND_E_UNSUPPORTED;
}

/* pec.c: /dev/trng, /dev/prng, /dev/uart0 */
int32_t pec_open(uint32_t kind, uint32_t flags) { (void)kind; (void)flags; return FND_E_UNSUPPORTED; }
int32_t pec_call(struct fnd_proc *proc, uint32_t kind, uint32_t rights,
                 const fnd_msg *req, fnd_msg *rep, uint32_t cap) {
    (void)proc; (void)kind; (void)rights; (void)req; (void)rep; (void)cap;
    return FND_E_UNSUPPORTED;
}
