/* R30 is the thread pointer. It points at the start of the TLS block and the
 * thread control block lies just below it (doc/spec_ABI.md section 9). */
static inline uintptr_t __get_tp()
{
	uintptr_t tp;
	__asm__ __volatile__ ("ADDI %0, R30, 0" : "=r"(tp));
	return tp;
}

#define TLS_ABOVE_TP
#define GAP_ABOVE_TP 0

#define MC_PC __gregs[32]
