/* QBE's test/abi10.ssa with its driver compiled by gcc (c2mir's 128-byte-aligned structs differ from gcc's): the IL
   is run through qbemir and called from here, and calls back into dmk and dtake here. tests/qbe-mir/run.sh. */
#include <stdio.h>
#include <stdlib.h>
#include "qbemir.h"

struct cp { long x; } __attribute__((aligned(128)));
struct g { long l; struct cp e; };
struct g dmk(long l, long x) { struct g g = { l, { x } }; return g; }
long dtake(int a, struct g g, int b) { return a*1000 + g.l*100 + g.e.x*10 + b; }

int
main(int argc, char **argv)
{
	static char buf[1 << 16];
	FILE *f = fopen(argv[1], "rb");
	size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
	QbeMir *q = qbemir_new(2);

	if (!n || qbemir_add_il(q, argv[1], buf, n) || qbemir_link(q, argc > 2)) {
		fprintf(stderr, "abi10-host: %s\n", n ? qbemir_error(q) : "cannot read the IL");
		return 3;
	}
	struct g (*mk)(long, long) = (struct g (*)(long, long))qbemir_sym(q, "mk");
	long (*take)(int, struct g, int) = (long (*)(int, struct g, int))qbemir_sym(q, "take");
	long (*call)(void) = (long (*)(void))qbemir_sym(q, "call");
	return !(take(1, mk(5, 7), 2) == 1572 && call() == 1572);
}
