/* Static linking only for now (doc/spec_ABI.md section 7.3). */
#define LDSO_ARCH "src32"

#define TPOFF_K 0

#define REL_SYMBOLIC    1
#define REL_GOT         65
#define REL_PLT         66
#define REL_RELATIVE    64
#define REL_COPY        67
#define REL_DTPMOD      69
#define REL_DTPOFF      70
#define REL_TPOFF       68

#define CRTJMP(pc,sp) __asm__ __volatile__( \
	"ADDI R28, %1, 0 ; JR %0" : : "r"(pc), "r"(sp) : "memory" )
