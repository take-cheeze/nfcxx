/* QBE's test/conaddr.ssa with its driver compiled by gcc (on aarch64 c2mir cannot read <signal.h>: its __uint128_t):
   the IL is run through qbemir and called from here, and refers to a and p here (the process's symbols, -rdynamic).
   tests/qbe-mir/run.sh, tests/qbe-mir/expected-aarch64. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include "qbemir.h"

char a[] = "qbe rocks";
void *p;
int ok;

static void
h(int sig, siginfo_t *si, void *unused)
{
	(void)sig;
	(void)unused;
	ok += si->si_addr == 0;
	exit(!(ok == 6));
}

int
main(int argc, char **argv)
{
	static char buf[1 << 16];
	FILE *f = fopen(argv[1], "rb");
	size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
	QbeMir *q = qbemir_new(2);

	if (!n || qbemir_add_il(q, argv[1], buf, n) || qbemir_link(q, argc > 2)) {
		fprintf(stderr, "conaddr-host: %s\n", n ? qbemir_error(q) : "cannot read the IL");
		return 3;
	}
	unsigned (*f0)(long) = (unsigned (*)(long))qbemir_sym(q, "f0");
	unsigned (*f1)(long) = (unsigned (*)(long))qbemir_sym(q, "f1");
	unsigned (*f2)(long, long) = (unsigned (*)(long, long))qbemir_sym(q, "f2");
	char *(*f3)(long) = (char *(*)(long))qbemir_sym(q, "f3");
	void (*f4)(void) = (void (*)(void))qbemir_sym(q, "f4");
	void (*writeto0)(void) = (void (*)(void))qbemir_sym(q, "writeto0");
	struct sigaction sa = {.sa_flags = SA_SIGINFO, .sa_sigaction = h};
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, 0);
	ok += f0(2) == 'e';
	ok += f1((long)a - 5) == 'o';
	ok += f2(4, 2) == 's';
	ok += *f3(0) == 'q';
	f4();
	ok += p == &p;
	writeto0(); /* will segfault */
	return 1;
}
