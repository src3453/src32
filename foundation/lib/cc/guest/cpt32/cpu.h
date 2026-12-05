/* What <foundation/sys.h> needs of <cpt32/cpu.h> when cc compiles it: the
 * system call is a function (syscall.a) instead of a Clang intrinsic. */
#ifndef CPT32_CPU_H
#define CPT32_CPU_H
#include <stdint.h>

uint32_t cpt32_syscall(uint32_t number, uint32_t context, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4);
#define CPT32_SYSCALL0(number) cpt32_syscall((number), 0u, 0u, 0u, 0u, 0u)
#define CPT32_SYSCALL1(number, a1) cpt32_syscall((number), 0u, (a1), 0u, 0u, 0u)
#define CPT32_SYSCALL2(number, a1, a2) cpt32_syscall((number), 0u, (a1), (a2), 0u, 0u)
#define CPT32_SYSCALL3(number, a1, a2, a3) cpt32_syscall((number), 0u, (a1), (a2), (a3), 0u)
#define CPT32_SYSCALL4(number, a1, a2, a3, a4) cpt32_syscall((number), 0u, (a1), (a2), (a3), (a4))

#endif
