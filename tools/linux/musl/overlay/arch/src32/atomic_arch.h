/* Extension a (doc/spec_CPU.md section 4.9): CAS, ASWAP, AADD and FENCE act on
 * an aligned word of main RAM. Everything else musl builds from a_cas. */
#define a_barrier a_barrier
static inline void a_barrier()
{
	__asm__ __volatile__ ("FENCE" : : : "memory");
}

#define a_cas a_cas
static inline int a_cas(volatile int *p, int t, int s)
{
	int old;
	__asm__ __volatile__ ("CAS %0, [%1], %2, %3"
		: "=&r"(old) : "r"(p), "r"(t), "r"(s) : "memory");
	return old;
}

#define a_swap a_swap
static inline int a_swap(volatile int *p, int v)
{
	int old;
	__asm__ __volatile__ ("ASWAP %0, [%1], %2"
		: "=&r"(old) : "r"(p), "r"(v) : "memory");
	return old;
}

#define a_fetch_add a_fetch_add
static inline int a_fetch_add(volatile int *p, int v)
{
	int old;
	__asm__ __volatile__ ("AADD %0, [%1], %2"
		: "=&r"(old) : "r"(p), "r"(v) : "memory");
	return old;
}
