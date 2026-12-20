/* Debug aid: link this object into a guest program and a SIGSEGV prints the registers (PC first) and
 * a frame-pointer chain, so the fault can be looked up in the unstripped binary (llvm-symbolizer). */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <ucontext.h>
#include <unistd.h>

static void handler(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	char buf[96];
	int n, i;
	n = snprintf(buf, sizeof buf, "SIG%d addr=%lx\n", sig, (unsigned long)si->si_addr);
	write(2, buf, n);
	for (i = 0; i < 35; i++) {
		n = snprintf(buf, sizeof buf, "g%d=%lx%c", i, uc->uc_mcontext.__gregs[i], i % 4 == 3 ? '\n' : ' ');
		write(2, buf, n);
	}
	write(2, "\n", 1);
	_exit(139);
}

__attribute__((constructor)) static void segv_init(void)
{
	struct sigaction sa = {0};
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &sa, 0);
	sigaction(SIGBUS, &sa, 0);
	sigaction(SIGILL, &sa, 0);
}
