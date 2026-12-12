/* tests/qbe-mir/il/abi_cc.ssa called from gcc's code and calling back into it, its functions made by MIR and then by
   the sljit tier: the C ABI between them, as gcc has it. tests/qbe-mir/run.sh. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "qbemir.h"

typedef struct { float f; int i; } Fi;
typedef struct { double a, b; } Dd;
typedef struct { long a, b, c; } Big;

double cg9(double a, double b, double c, double d, double e, double f, double g, double h, double i, float j, int k)
{
	return a + b + c + d + e + f + g + h * 100 + i * 10 + j + k;
}

Dd cdd(Fi p, Dd q, Big r) { return (Dd){p.f + q.a + r.a, p.i + q.b + r.c}; }

double
cva(int n, ...)
{
	va_list ap;
	double s;

	va_start(ap, n);
	s = va_arg(ap, double);
	s += va_arg(ap, int);
	s += va_arg(ap, double);
	va_end(ap);
	return n == 3 ? s : -1;
}

int
main(int argc, char **argv)
{
	static char buf[1 << 16];
	FILE *f = fopen(argv[1], "rb");
	size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
	int bad = 0;

	for (int sl = 0; sl < 2; sl++) {
		QbeMir *q = qbemir_new(2);
		if (sl)
			qbemir_sljit(q, 1);
		if (!n || qbemir_add_il(q, argv[1], buf, n) || qbemir_link(q, argc > 2)) {
			fprintf(stderr, "abi_cc-host: %s\n", n ? qbemir_error(q) : "cannot read the IL");
			return 3;
		}
		double (*qf9)(double, double, double, double, double, double, double, double, double, float, int) =
			(double (*)(double, double, double, double, double, double, double, double, double, float, int))
			qbemir_sym(q, "qf9");
		Dd (*qdd)(Fi, Dd, Big) = (Dd (*)(Fi, Dd, Big))qbemir_sym(q, "qdd");
		double (*qcall)(void) = (double (*)(void))qbemir_sym(q, "qcall");
		double r9 = qf9(1, 2, 3, 4, 5, 6, 7, 8, 9, 0.5f, 3);
		Dd rd = qdd((Fi){1.5f, 2}, (Dd){3.25, 4.5}, (Big){10, 20, 30});
		double rc = qcall();
		if (r9 != 28 + 800 + 90 + 0.5 + 3 + 9 || rd.a != 14.75 || rd.b != 36.5 || rc != 59.5) {
			fprintf(stderr, "abi_cc-host (%s): qf9 %g, qdd { %g, %g }, qcall %g\n", sl ? "sljit" : "MIR", r9, rd.a, rd.b,
			        rc);
			bad = 1;
		}
		qbemir_free(q);
	}
	return bad;
}
