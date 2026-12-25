/* tests/qbe-mir/il/abi_stack.ssa called from the C compiler's code and calling back into it, its functions made by MIR and
   then by the sljit tier. tests/qbe-mir/run.sh. */
#include <stdarg.h>
#include <stdio.h>
#include "qbemir.h"

typedef struct { float a, b, c; } F3;
typedef struct { int a, b, c; } I3;

#define MIX long a, long b, long c, long d, long e, long f, long g, long h, double p, double q, double r, double s, double t, \
	double u, double v, double w, signed char i1, short i2, int i3, unsigned char i4, long i5, float f1, F3 f2, double f3, \
	unsigned short i6, I3 i7
#define VA long a, long b, long c, long d, long e, long f, long g, long h, int i, signed char j, ...

double
cmix(MIX)
{
	return i1 + i2 * 2 + i3 * 4 + i4 * 8 + i5 * 16 + i6 * 32 + i7.c * 64 + h + (double)f1 + (f2.a + f2.b * 2 + f2.c * 4) + f3 * 8 + w;
}

double
cva(VA)
{
	va_list ap;
	va_start(ap, j);
	int x = va_arg(ap, int);
	double y = va_arg(ap, double);
	long z = va_arg(ap, long);
	va_end(ap);
	return i * 1000 + j * 100 + x + z + y;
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
			fprintf(stderr, "abi_stack-host: %s\n", n ? qbemir_error(q) : "cannot read the IL");
			return 3;
		}
		double (*qmix)(MIX) = (double (*)(MIX))qbemir_sym(q, "qmix");
		double (*qva)(VA) = (double (*)(VA))qbemir_sym(q, "qva");
		double (*qcallmix)(void) = (double (*)(void))qbemir_sym(q, "qcallmix");
		double (*qcallva)(void) = (double (*)(void))qbemir_sym(q, "qcallva");
#define MIXV 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8, -3, -300, 70000, 200, 5000000000, 0.5f, (F3){1.5f, 2.5f, 3.5f}, \
	2.25, 60000, (I3){10, 20, 30}
#define VAV 1, 2, 3, 4, 5, 6, 7, 8, 9, -4, 11, 0.25, 100000L
		double m = cmix(MIXV), v = cva(VAV), r[4] = {qmix(MIXV), qcallmix(), qva(VAV), qcallva()};
		if (r[0] != m || r[1] != m || r[2] != v || r[3] != v) {
			fprintf(stderr, "abi_stack-host (%s): qmix %f, qcallmix %f (not %f), qva %f, qcallva %f (not %f)\n",
			        sl ? "sljit" : "MIR", r[0], r[1], m, r[2], r[3], v);
			bad = 1;
		}
		qbemir_free(q);
	}
	return bad;
}
