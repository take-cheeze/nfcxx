/* The sljit tier against MIR (docs/notes/qbe-mir.md, "sljit tier"): the time to make the code of IL units, and the
   time a kernel of them runs.

     bench MODE REPS FILE.ssa... [-- FN ARG]

   MODE is sljit (the sljit tier, MIR -O2 for what sljit leaves), O0, O1 or O2 (MIR alone, at that level). Each of REPS
   rounds adds the units to a new context and links it eagerly (every function compiled); the best round's times are
   printed: translate (QBE's parser and qbemir's MIR translation, and sljit's compilation in the sljit mode) and link
   (MIR's code generation). With -- FN ARG, the exported function FN(ARG) (long (long)) then runs, best of 3 (N
   calls with -- FN ARG N: their total, the first's and the best's times are printed). In the sljit mode tiering
   (QBEMIR_TIERUP) makes hot functions again with MIR as they run: its count and time are printed too.
   Built by tests/qbe-mir/sljit.sh and tests/qbe-mir/tierup.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "qbemir.h"

static double
now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static char *
slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	char *b;
	long n;

	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	b = malloc(n + 1);
	if (!b || fread(b, 1, n, f) != (size_t)n)
		exit(2);
	fclose(f);
	*len = n;
	return b;
}

int
main(int argc, char **argv)
{
	const char *mode, *fname = 0;
	char *text[64];
	size_t len[64];
	int reps, nf = 0, sl, opt;
	long arg = 0, ncall = 3;
	int calls = 0;
	double bt = 1e9, bl = 1e9, slms = 0;
	size_t made = 0, refused = 0;
	QbeMir *q = 0;

	if (argc < 4) {
		fprintf(stderr, "usage: bench sljit|O0|O1|O2 REPS FILE.ssa... [-- FN ARG]\n");
		return 2;
	}
	mode = argv[1];
	reps = atoi(argv[2]);
	sl = strcmp(mode, "sljit") == 0;
	opt = sl ? 2 : atoi(mode + 1);
	for (int a = 3; a < argc; a++) {
		if (strcmp(argv[a], "--") == 0 && a + 2 < argc) {
			fname = argv[a + 1];
			arg = atol(argv[a + 2]);
			if (a + 3 < argc)
				ncall = atol(argv[a + 3]), calls = 1;
			break;
		}
		if (nf < 64 && !(text[nf] = slurp(argv[a], &len[nf]))) {
			fprintf(stderr, "bench: cannot read %s\n", argv[a]);
			return 2;
		}
		nf++;
	}
	for (int r = 0; r < reps; r++) {
		double t0, t1, t2;
		size_t m, x;
		double ms;
		if (q)
			qbemir_free(q);
		q = qbemir_new(opt);
		if (!q || (sl && qbemir_sljit(q, 1)))
			return 2;
		t0 = now();
		for (int n = 0; n < nf; n++)
			if (qbemir_add_il(q, "unit", text[n], len[n])) {
				fprintf(stderr, "bench: %s\n", qbemir_error(q));
				return 3;
			}
		t1 = now();
		if (qbemir_link(q, 0)) {
			fprintf(stderr, "bench: %s\n", qbemir_error(q));
			return 3;
		}
		t2 = now();
		qbemir_sljit_stats(q, &m, &x, &ms);
		if (t1 - t0 + t2 - t1 < bt + bl) {
			bt = t1 - t0;
			bl = t2 - t1;
			made = m;
			refused = x;
			slms = ms;
		}
	}
	printf("%-5s translate %8.3f ms  link %8.3f ms  total %8.3f ms", mode, bt, bl, bt + bl);
	if (sl)
		printf("  (sljit: %zu functions in %.3f ms, %zu to MIR)", made, slms, refused);
	if (fname) {
		long (*f)(long) = (long (*)(long))qbemir_sym(q, fname);
		double best = 1e9, first = 0, all = now();
		long v = 0;
		if (!f) {
			fprintf(stderr, "bench: no %s\n", fname);
			return 3;
		}
		for (long r = 0; r < ncall; r++) {
			double t0 = now();
			v = f(arg);
			if (now() - t0 < best)
				best = now() - t0;
			if (r == 0)
				first = now() - t0;
		}
		all = now() - all;
		printf("  %s(%ld) = %ld in %.2f ms", fname, arg, v, best);
		if (calls)
			printf(" (%ld calls: %.2f ms, the first %.2f ms)", ncall, all, first);
		if (sl) {
			size_t nt;
			double tms;
			qbemir_tier_stats(q, &nt, &tms);
			printf(" (tiered %zu in %.2f ms)", nt, tms);
		}
	}
	printf("\n");
	return 0;
}
