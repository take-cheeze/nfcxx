/* Volatile loads are made exactly once each, in order, used or not (tests/qbe-mir/reader.sh): the function reads a page that
   faults, and the SIGSEGV handler notes each address read. On x86-64 it opens the page for the one instruction (the trap
   flag) and closes it again, so every load is seen; elsewhere the page stays open after the first one, which is the unused
   load.   vload-host [--sljit] [-O N] [--eager] */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __x86_64__
#include <ucontext.h>
#endif
#include <unistd.h>
#include "qbemir.h"

static const char il[] =
	"export function l $f(l %p) {\n@start\n"
	"	%u =w vloadub %p\n"                 /* not used */
	"	%q =l add %p, 8\n"
	"	%a =w vloadsw %q\n	%b =w vloadsw %q\n"   /* the same twice */
	"	jnz 1, @one, @two\n@one\n"
	"	%c =w vloadsw %q\n"                 /* and again in the next block */
	"	%r =l add %p, 16\n	%d =l vload %r\n"  /* not used */
	"	%s =l add %p, 24\n	%e =d vload %s\n	%g =l dtosi %e\n"
	"	jmp @two\n@two\n"
	"	%v =w phi @start 0, @one %c\n"
	"	%x =w add %a, %b\n	%x =w add %x, %v\n	%y =l extsw %x\n	%y =l add %y, %p\n"
	"	%t =l add %p, 32\n	%w =w vloadsh %t\n"   /* not used */
	"	ret %y\n}\n";
static const int want[] = {0, 8, 8, 8, 16, 24, 32};
enum { N = sizeof want / sizeof *want };

static char *page;
static volatile int at[64], n;

static void
segv(int s, siginfo_t *i, void *u)
{
	char *a = i->si_addr;
	(void)s, (void)u;
	if (a < page || a >= page + 4096 || n == 64)
		_exit(9);
	at[n++] = a - page;
	mprotect(page, 4096, PROT_READ | PROT_WRITE);
#ifdef __x86_64__
	((ucontext_t *)u)->uc_mcontext.gregs[REG_EFL] |= 0x100;
#endif
}

static void
trap(int s, siginfo_t *i, void *u)
{
	(void)s, (void)i;
	mprotect(page, 4096, PROT_NONE);
#ifdef __x86_64__
	((ucontext_t *)u)->uc_mcontext.gregs[REG_EFL] &= ~0x100;
#endif
}

int
main(int argc, char **argv)
{
	int opt = 2, sl = 0, lazy = 1, bad = 0, k;
	long (*f)(char *), r;
	QbeMir *q;

	for (int a = 1; a < argc; a++)
		if (strcmp(argv[a], "--sljit") == 0) sl = 1;
		else if (strcmp(argv[a], "--eager") == 0) lazy = 0;
		else if (strcmp(argv[a], "-O") == 0 && a + 1 < argc) opt = atoi(argv[++a]);
	page = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	*(int *)(page + 8) = 5;
	*(double *)(page + 24) = 1;
	mprotect(page, 4096, PROT_NONE);
	sigaction(SIGSEGV, &(struct sigaction){.sa_sigaction = segv, .sa_flags = SA_SIGINFO}, 0);
	sigaction(SIGBUS, &(struct sigaction){.sa_sigaction = segv, .sa_flags = SA_SIGINFO}, 0);   /* (macOS's) */
	sigaction(SIGTRAP, &(struct sigaction){.sa_sigaction = trap, .sa_flags = SA_SIGINFO}, 0);
	q = qbemir_new(opt);
	if (!q || (sl && qbemir_sljit(q, 1)) || qbemir_add_il(q, "vload", il, sizeof il - 1) || qbemir_link(q, lazy)
	|| !(f = (long (*)(char *))qbemir_sym(q, "f"))) {
		fprintf(stderr, "vload-host: %s\n", q ? qbemir_error(q) : "no context");
		return 2;
	}
	r = f(page);
#ifdef __x86_64__
	k = N;
#else
	k = 1;
#endif
	for (int i = 0; i < k; i++)
		bad |= n != k || at[i] != want[i];
	if (r != (long)page + 15)
		printf("the value is off by %ld\n", r - (long)page - 15), bad = 1;
	if (bad) {
		printf("loads at:");
		for (int i = 0; i < n; i++)
			printf(" %d", at[i]);
		printf("\n");
	}
	return bad;
}
