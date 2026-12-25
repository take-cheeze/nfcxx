/* QBE's test/isel2.ssa with its driver compiled by the host's compiler (macOS's <math.h> gives c2mir a NAN that calls
   __nan, which no library defines): the IL is run through qbemir and called from here. tests/qbe-mir/run.sh,
   tests/qbe-mir/expected-macos. */
#include <math.h>
#include <stdio.h>
#include "qbemir.h"

int
main(int argc, char **argv)
{
	/* each comparison's result by the operands: less, equal, greater, unordered */
	static const struct { const char *f; int want[4]; } t[] = {
		{"lt", {1, 0, 0, 0}}, {"le", {1, 1, 0, 0}}, {"gt", {0, 0, 1, 0}}, {"ge", {0, 1, 1, 0}},
		{"eq1", {0, 1, 0, 0}}, {"eq2", {0, 1, 0, 0}}, {"eq3", {0, 1, 0, 0}},
		{"ne1", {1, 0, 1, 1}}, {"ne2", {1, 0, 1, 1}}, {"ne3", {1, 0, 1, 1}},
		{"o", {1, 1, 1, 0}}, {"uo", {0, 0, 0, 1}},
	};
	static const double x[4] = {0, 0, 1, NAN}, y[4] = {1, 0, 0, NAN};
	static char buf[1 << 16];
	FILE *f = fopen(argv[1], "rb");
	size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
	int bad = 0;

	for (int sl = 0; sl < 2; sl++) {
		QbeMir *q = qbemir_new(2);
		if (sl)
			qbemir_sljit(q, 1);
		if (!n || qbemir_add_il(q, argv[1], buf, n) || qbemir_link(q, argc > 2)) {
			fprintf(stderr, "isel2-host: %s\n", n ? qbemir_error(q) : "cannot read the IL");
			return 3;
		}
		for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
			int (*cmp)(double, double) = (int (*)(double, double))qbemir_sym(q, t[i].f);
			for (int k = 0; k < 4; k++)
				if (cmp(x[k], y[k]) != t[i].want[k]) {
					fprintf(stderr, "isel2-host (%s): %s(%g, %g) is not %d\n", sl ? "sljit" : "MIR", t[i].f, x[k],
					        y[k], t[i].want[k]);
					bad = 1;
				}
		}
		qbemir_free(q);
	}
	return bad;
}
