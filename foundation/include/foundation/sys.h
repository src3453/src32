#ifndef FOUNDATION_SYS_H
#define FOUNDATION_SYS_H
#include <cpt32/cpu.h>
#include <foundation/abi.h>
#include <foundation/ipc.h>

/* User-mode system call wrappers (doc/spec_Foundation.md §7, §12). They are
 * macros over the cpt32_syscall intrinsic, so they expand inline and also
 * work in code that may not call outside its granted range. */
#define fnd_sys_info(selector, buffer, cap)                                           \
    ((int32_t)CPT32_SYSCALL3(FND_SYS_INFO, (selector), (uint32_t)(uintptr_t)(buffer), (cap)))
#define fnd_sys_cpu_perf(buffer) \
    fnd_sys_info(FND_SYSINFO_CPU_PERF, (buffer), FND_SYSINFO_CPU_PERF_BYTES)
#define fnd_sys_yield() ((int32_t)CPT32_SYSCALL0(FND_SYS_YIELD))
#define fnd_sys_sleep(ticks) ((int32_t)CPT32_SYSCALL1(FND_SYS_SLEEP, (ticks)))
#define fnd_sys_thread_exit(code) ((void)CPT32_SYSCALL1(FND_SYS_THREAD_EXIT, (uint32_t)(code)))
#if defined(__SRC32_CALL_ABI__) && __SRC32_CALL_ABI__ == 2
/* Call ABI 2 (doc/spec_WAX_v4.md §11.3): a function pointer is the address of
 * a descriptor, but the kernel starts a thread at a code address. The thread
 * starts in this relay, which calls entry with arg: both are left in the 8
 * bytes at sp, and the relay's own stack argument lies in the 8 below them. */
struct fnd_thread_start {
    void (*entry)(uint32_t arg);
    uint32_t arg;
};
static __attribute__((noinline, used)) void fnd_thread_relay(const struct fnd_thread_start *start) {
    start->entry(start->arg);
    for (;;)
        fnd_sys_thread_exit(0);
}
static inline int32_t fnd_thread_create2(void (*entry)(uint32_t), void *sp, uint32_t arg) {
    struct fnd_thread_start *start = (struct fnd_thread_start *)sp;
    uint32_t *frame = (uint32_t *)sp - 2;
    start->entry = entry;
    start->arg = arg;
    frame[0] = (uint32_t)(uintptr_t)start;
    uint32_t code = *(const volatile uint32_t *)(uintptr_t)&fnd_thread_relay; /* descriptor word 0 */
    return (int32_t)CPT32_SYSCALL3(FND_SYS_THREAD_CREATE, code, (uint32_t)(uintptr_t)frame, 0u);
}
#define fnd_sys_thread_create(entry, sp, arg) \
    fnd_thread_create2((void (*)(uint32_t))(uintptr_t)(entry), (sp), (arg))
#else
#define fnd_sys_thread_create(entry, sp, arg)                                         \
    ((int32_t)CPT32_SYSCALL3(FND_SYS_THREAD_CREATE, (uint32_t)(uintptr_t)(entry), (uint32_t)(uintptr_t)(sp), (arg)))
#endif
#define fnd_sys_proc_exit(code) ((void)CPT32_SYSCALL1(FND_SYS_PROC_EXIT, (uint32_t)(code)))
#define fnd_sys_time_get(selector) ((int32_t)CPT32_SYSCALL1(FND_SYS_TIME_GET, (selector)))
#define fnd_sys_ipc_call(ch, req, rep)                                                \
    ((int32_t)CPT32_SYSCALL3(FND_SYS_IPC_CALL, (ch), (uint32_t)(uintptr_t)(req), (uint32_t)(uintptr_t)(rep)))
#define fnd_sys_ipc_recv(port, rcv)                                                   \
    ((int32_t)CPT32_SYSCALL2(FND_SYS_IPC_RECV, (port), (uint32_t)(uintptr_t)(rcv)))
#define fnd_sys_ipc_reply(token, msg)                                                 \
    ((int32_t)CPT32_SYSCALL2(FND_SYS_IPC_REPLY, (token), (uint32_t)(uintptr_t)(msg)))
#define fnd_sys_ipc_reply_recv(token, msg, port, rcv)                                 \
    ((int32_t)CPT32_SYSCALL4(FND_SYS_IPC_REPLY_RECV, (token), (uint32_t)(uintptr_t)(msg), (port), \
                             (uint32_t)(uintptr_t)(rcv)))
#define fnd_sys_port_create() ((int32_t)CPT32_SYSCALL0(FND_SYS_PORT_CREATE))
#define fnd_sys_chan_create(port, badge) ((int32_t)CPT32_SYSCALL2(FND_SYS_CHAN_CREATE, (port), (badge)))
#define fnd_sys_handle_close(h) ((int32_t)CPT32_SYSCALL1(FND_SYS_HANDLE_CLOSE, (h)))
#define fnd_sys_handle_dup(h) ((int32_t)CPT32_SYSCALL1(FND_SYS_HANDLE_DUP, (h)))
#define fnd_sys_wait(h, timeout, code)                                                \
    ((int32_t)CPT32_SYSCALL3(FND_SYS_WAIT, (h), (timeout), (uint32_t)(uintptr_t)(code)))
#define fnd_sys_proc_spawn(spawn) ((int32_t)CPT32_SYSCALL1(FND_SYS_PROC_SPAWN, (uint32_t)(uintptr_t)(spawn)))
/* Parent: PROCESS handle; child: 0. VM and a single live thread required. */
#define fnd_sys_proc_fork() ((int32_t)CPT32_SYSCALL0(FND_SYS_PROC_FORK))
#define fnd_sys_proc_kill(h) ((int32_t)CPT32_SYSCALL1(FND_SYS_PROC_KILL, (h)))
#define fnd_sys_proc_startup(buf, cap)                                                \
    ((int32_t)CPT32_SYSCALL2(FND_SYS_PROC_STARTUP, (uint32_t)(uintptr_t)(buf), (cap)))
#define fnd_sys_mem_grow(delta) ((int32_t)CPT32_SYSCALL1(FND_SYS_MEM_GROW, (delta)))
#define fnd_sys_irq_bind(irq, port) ((int32_t)CPT32_SYSCALL2(FND_SYS_IRQ_BIND, (irq), (port)))
#define fnd_sys_irq_ack(irq) ((int32_t)CPT32_SYSCALL1(FND_SYS_IRQ_ACK, (irq)))
#define fnd_sys_svc_register(name, port)                                              \
    ((int32_t)CPT32_SYSCALL2(FND_SYS_SVC_REGISTER, (uint32_t)(uintptr_t)(name), (port)))
#define fnd_sys_blk_io(blk) ((int32_t)CPT32_SYSCALL1(FND_SYS_BLK_IO, (uint32_t)(uintptr_t)(blk)))
#define fnd_sys_svc_lookup(name) ((int32_t)CPT32_SYSCALL1(FND_SYS_SVC_LOOKUP, (uint32_t)(uintptr_t)(name)))
#define fnd_sys_debug_write(buffer, len)                                              \
    ((int32_t)CPT32_SYSCALL2(FND_SYS_DEBUG_WRITE, (uint32_t)(uintptr_t)(buffer), (len)))

#endif
