/* Debug aid: link this object into a guest program and a SIGSEGV prints the registers (PC first) and
 * the fault address, so the fault can be looked up in the unstripped binary (llvm-nm -C | sort).
 * Programs that install their own SIGSEGV handler: link with -Wl,--wrap=sigaction, and this one stays. */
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

int __real_sigaction(int, const struct sigaction *, struct sigaction *);
int __wrap_sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
	if (act && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL))
		act = 0;
	return __real_sigaction(sig, act, old);
}

__attribute__((constructor)) static void segv_init(void)
{
	struct sigaction sa = {0};
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	__real_sigaction(SIGSEGV, &sa, 0);
	__real_sigaction(SIGBUS, &sa, 0);
	__real_sigaction(SIGILL, &sa, 0);
}
