/* SYSCALL 0, number in R8, arguments in R1-R6, result in R1 (doc/spec_ABI.md
 * section 12.1). A 64-bit argument takes an even-numbered word and a pair of
 * registers, the high word first, which is the order of the big-endian union. */
#define __SYSCALL_LL_E(x) \
((union { long long ll; long l[2]; }){ .ll = x }).l[0], \
((union { long long ll; long l[2]; }){ .ll = x }).l[1]
#define __SYSCALL_LL_O(x) 0, __SYSCALL_LL_E((x))

/* fadvise64_64 takes the advice second, as sync_file_range2 takes its flags. */
#define SYSCALL_FADVISE_6_ARG

#define __asm_syscall(...) \
	__asm__ __volatile__ ("SYSCALL 0" \
	: "+r"(r1) : __VA_ARGS__ : "memory"); \
	return r1;

static inline long __syscall0(long n)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1");
	__asm__ __volatile__ ("SYSCALL 0" : "=r"(r1) : "r"(r8) : "memory");
	return r1;
}

static inline long __syscall1(long n, long a)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	__asm_syscall("r"(r8))
}

static inline long __syscall2(long n, long a, long b)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	register long r2 __asm__("r2") = b;
	__asm_syscall("r"(r8), "r"(r2))
}

static inline long __syscall3(long n, long a, long b, long c)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	register long r2 __asm__("r2") = b;
	register long r3 __asm__("r3") = c;
	__asm_syscall("r"(r8), "r"(r2), "r"(r3))
}

static inline long __syscall4(long n, long a, long b, long c, long d)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	register long r2 __asm__("r2") = b;
	register long r3 __asm__("r3") = c;
	register long r4 __asm__("r4") = d;
	__asm_syscall("r"(r8), "r"(r2), "r"(r3), "r"(r4))
}

static inline long __syscall5(long n, long a, long b, long c, long d, long e)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	register long r2 __asm__("r2") = b;
	register long r3 __asm__("r3") = c;
	register long r4 __asm__("r4") = d;
	register long r5 __asm__("r5") = e;
	__asm_syscall("r"(r8), "r"(r2), "r"(r3), "r"(r4), "r"(r5))
}

static inline long __syscall6(long n, long a, long b, long c, long d, long e, long f)
{
	register long r8 __asm__("r8") = n;
	register long r1 __asm__("r1") = a;
	register long r2 __asm__("r2") = b;
	register long r3 __asm__("r3") = c;
	register long r4 __asm__("r4") = d;
	register long r5 __asm__("r5") = e;
	register long r6 __asm__("r6") = f;
	__asm_syscall("r"(r8), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r6))
}

#define IPC_64 0
