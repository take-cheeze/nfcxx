/* The profile-guided tier-up under threads (tests/qbe-mir/tierprof.sh; docs/notes/qbe-mir.md, "Profile-guided
   tier-up"): the kernels of KERNELS.ssa (sljit/prof-kernels.ssa) run in four threads at once in a context with the
   sljit tier, so that the call sites' targets are recorded and the tier-ups made while other threads run the same
   functions; each result is checked against a context of MIR's code alone.

     prof-host KERNELS.ssa      (QBEMIR_TIERUP, QBEMIR_TIERBG, QBEMIR_TIERINLINE, QBEMIR_TIERDEVIRT in the environment)

   Prints the runs that agreed and what the profile did; exit status 1 when a run differs. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "qbemir.h"

static const struct { const char *name; long arg; } ks[] = {
	{"kvirt", 7}, {"kfnptr", 5}, {"kinl2", 3}, {"kpfib", 16}, {"kinlrows", 4}, {"kinl", 2}, {"kvalue", 30},
};
enum { NK = sizeof ks / sizeof ks[0], NT = 4, ROUNDS = 40 };
static long (*fn[NK])(long), want[NK];
static int bad[NT];

static void *
work(void *p)
{
	int t = (int)(long)p;
	for (int r = 0; r < ROUNDS; r++)
		for (int k = 0; k < NK; k++) {
			int j = (k + t) % NK;
			if (fn[j](ks[j].arg) != want[j])
				bad[t]++;
		}
	return 0;
}

static QbeMir *
context(const char *text, size_t len, int sl)
{
	QbeMir *q = qbemir_new(2);
	if (!q || (sl && qbemir_sljit(q, 1)) || qbemir_add_il(q, "kernels", text, len) || qbemir_link(q, 0)) {
		fprintf(stderr, "prof-host: %s\n", q ? qbemir_error(q) : "no context");
		exit(2);
	}
	return q;
}

int
main(int argc, char **argv)
{
	FILE *f = argc > 1 ? fopen(argv[1], "rb") : 0;
	char *text;
	long len;
	pthread_t th[NT];
	size_t tiered, inl, inlf, dev, ver;
	double ms;
	int nbad = 0;

	if (!f)
		return 2;
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	text = malloc(len + 1);
	if (!text || fread(text, 1, len, f) != (size_t)len)
		return 2;
	fclose(f);
	QbeMir *m = context(text, len, 0), *q = context(text, len, 1);
	for (int k = 0; k < NK; k++) {
		long (*mf)(long) = (long (*)(long))qbemir_sym(m, ks[k].name);
		fn[k] = (long (*)(long))qbemir_sym(q, ks[k].name);
		if (!mf || !fn[k])
			return 2;
		want[k] = mf(ks[k].arg);
	}
	for (long t = 0; t < NT; t++)
		pthread_create(&th[t], 0, work, (void *)t);
	for (int t = 0; t < NT; t++) {
		pthread_join(th[t], 0);
		nbad += bad[t];
	}
	qbemir_tier_stats(q, &tiered, &ms);
	qbemir_prof_stats(q, &inl, &inlf, &dev, &ver);
	printf("%d of %d runs as MIR's code alone; %zu tiered, %zu calls inlined, %zu indirect calls test for their target, "
	       "%zu versions\n", NT * ROUNDS * NK - nbad, NT * ROUNDS * NK, tiered, inl, dev, ver);
	qbemir_free(q);
	qbemir_free(m);
	return nbad != 0;
}
