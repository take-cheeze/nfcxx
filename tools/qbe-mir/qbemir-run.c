/* qbemir-run: run QBE IL in this process through qbemir (docs/notes/qbe-mir.md).

     qbemir-run [-O N] [--eager] [--dump] [--time] [--cache DIR] [--sljit] [-l LIB]... [--driver FILE.c]... FILE.ssa... [-- ARG...]
     qbemir-run --cache-trim DIR

   Each FILE.ssa is a unit of QBE IL; each --driver FILE.c a unit of C, compiled by MIR's c2mir into the same context
   (QBE's tests keep their C drivers this way). After linking, main(argc, argv) of any unit runs and its value is the
   exit status. --eager compiles every function at link time (the default compiles each on its first call); --dump
   prints the MIR of every unit on standard error; --time prints the time of each step on standard error (with --cache
   also, at exit, how many functions came from the cache, how many were compiled and how many units were parsed);
   --cache DIR keeps the machine
   code in DIR for the next run of the same units (qbemir_cache); --sljit compiles each function sljit can take with
   sljit, the baseline tier (qbemir_sljit; QBEMIR_TIER=sljit in the environment does the same), and hot ones again with
   MIR (tiering: QBEMIR_TIERUP=N, the count of calls and loop iterations, 0 for none; QBEMIR_OSR=1: a frame in a hot
   loop goes over to MIR's code within its call); -l loads a shared library (-lstdc++, or a path) whose
   MIR (tiering: QBEMIR_TIERUP=N, the count of calls and loop iterations, 0 for none; what the sljit code's profile
   does at a tier-up: QBEMIR_TIERINLINE=N, QBEMIR_TIERDEVIRT=0, QBEMIR_TIERVALUES=1, see qbemir.h's
   qbemir_prof_stats); -l loads a shared library (-lstdc++, or a path) whose
   symbols the units then find through dlsym. --cache-trim DIR only trims the cache in DIR to its bound
   (QBEMIR_CACHE_MAX), as every write to it does (qbemir_cache_trim). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dlfcn.h>

#include "qbemir.h"

static double
now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* the whole file: read in chunks, so that a pipe or a process substitution (<(...)), whose size is unknown, works too */
static char *
slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	char *b = 0, *nb;
	size_t n = 0, cap = 0, got;

	if (!f)
		return 0;
	for (;;) {
		if (cap - n < 65536) {
			cap = cap ? cap * 2 : 1 << 16;
			if (!(nb = realloc(b, cap + 1))) {
				free(b);
				fclose(f);
				return 0;
			}
			b = nb;
		}
		got = fread(b + n, 1, cap - n, f);
		n += got;
		if (got == 0)
			break;
	}
	if (ferror(f)) {
		free(b);
		fclose(f);
		return 0;
	}
	b[n] = 0;
	fclose(f);
	*len = n;
	return b;
}

static QbeMir *theq;
static int timing;

static void
savecache(void)
{
	size_t ld, mk;
	if (qbemir_cache_save(theq))
		fprintf(stderr, "qbemir-run: the cache could not be written\n");
	size_t parsed, tiered;
	int whole = qbemir_cache_whole(theq, &parsed, &tiered);
	qbemir_cache_stats(theq, &ld, &mk);
	if (timing)
		fprintf(stderr, "qbemir-run: %zu functions from the cache, %zu compiled, %zu units parsed%s%s\n", ld, mk, parsed,
		        whole ? " (the whole image)" : "", tiered ? " (tiered code from the cache)" : "");
}

int
main(int argc, char **argv)
{
	int opt = 2, eager = 0, dump = 0, tm = 0, sljit = 0, a, rc;
	const char *il[256], *c[256];
	int nil = 0, nc = 0;
	double t0, t1, t2;
	QbeMir *q;
	int (*mainf)(int, char **);
	const char *cache = 0;

	for (a = 1; a < argc; a++) {
		if (strcmp(argv[a], "--") == 0) {
			a++;
			break;
		} else if (strcmp(argv[a], "-O") == 0 && a+1 < argc)
			opt = atoi(argv[++a]);
		else if (strncmp(argv[a], "-O", 2) == 0 && argv[a][2])
			opt = atoi(argv[a] + 2);
		else if (strcmp(argv[a], "--eager") == 0)
			eager = 1;
		else if (strcmp(argv[a], "--dump") == 0)
			dump = 1;
		else if (strcmp(argv[a], "--time") == 0)
			tm = 1;
		else if (strcmp(argv[a], "--sljit") == 0)
			sljit = 1;
		else if (strcmp(argv[a], "--cache") == 0 && a+1 < argc)
			cache = argv[++a];
		else if (strcmp(argv[a], "--cache-trim") == 0 && a == 1 && argc == 3) {
			if (qbemir_cache_trim(argv[2], 0) == 0)
				return 0;
			fprintf(stderr, "qbemir-run: cannot read the cache %s\n", argv[2]);
			return 2;
		}
		else if (strncmp(argv[a], "-l", 2) == 0 && (argv[a][2] || a+1 < argc)) {
			/* a shared library whose symbols the units may use (libstdc++ for C++ from Path B): -lNAME or a path */
			const char *l = argv[a][2] ? argv[a] + 2 : argv[++a];
			char nm[512];
			if (strchr(l, '/') || strstr(l, ".so"))
				snprintf(nm, sizeof nm, "%s", l);
			else
				snprintf(nm, sizeof nm, "lib%s.so", l);
			if (!dlopen(nm, RTLD_NOW | RTLD_GLOBAL)) {
				fprintf(stderr, "qbemir-run: %s\n", dlerror());
				return 2;
			}
		} else if (strcmp(argv[a], "--driver") == 0 && a+1 < argc && nc < 256)
			c[nc++] = argv[++a];
		else if (argv[a][0] == '-') {
			fprintf(stderr, "usage: qbemir-run [-O N] [--eager] [--dump] [--time] [--cache DIR] [--sljit] [-l LIB]... [--driver FILE.c]... FILE.ssa... [-- ARG...]\n"
			                "       qbemir-run --cache-trim DIR\n");
			return 2;
		} else if (nil < 256)
			il[nil++] = argv[a];
	}
	q = qbemir_new(opt);
	if (!q) {
		fprintf(stderr, "qbemir-run: MIR could not be set up\n");
		return 2;
	}
	if (sljit && qbemir_sljit(q, 1)) {
		fprintf(stderr, "qbemir-run: the sljit tier cannot be set up\n");
		return 2;
	}
	if (cache && qbemir_cache(q, cache)) {
		fprintf(stderr, "qbemir-run: cannot use the cache %s\n", cache);
		return 2;
	}
	t0 = now();
	for (int n = 0; n < nil + nc; n++) {
		const char *path = n < nil ? il[n] : c[n - nil];
		size_t len;
		char *text = slurp(path, &len);
		if (!text) {
			fprintf(stderr, "qbemir-run: cannot read %s\n", path);
			return 2;
		}
		rc = n < nil ? qbemir_add_il(q, path, text, len) : qbemir_add_c(q, path, text, len);
		free(text);
		if (rc) {
			fprintf(stderr, "qbemir-run: %s\n", qbemir_error(q));
			return 3;
		}
	}
	if (dump)
		qbemir_dump(q, stderr);
	t1 = now();
	if (qbemir_link(q, !eager)) {
		fprintf(stderr, "qbemir-run: %s\n", qbemir_error(q));
		return 3;
	}
	t2 = now();
	if (cache) {   /* the functions compiled lazily from now on are saved when the program exits, after its destructors */
		theq = q;
		timing = tm;
		atexit(savecache);
	}
	qbemir_init(q);
	mainf = (int (*)(int, char **))qbemir_sym(q, "main");
	if (!mainf) {
		fprintf(stderr, "qbemir-run: no main\n");
		return 3;
	}
	argv[a-1] = (char *)(nil ? il[0] : "qbemir-run");
	rc = mainf(argc - a + 1, argv + a - 1);
	fflush(stdout);
	if (tm) {
		size_t made, refused;
		double ms;
		fprintf(stderr, "qbemir-run: translate %.2f ms, link%s %.2f ms, run %.2f ms\n", t1 - t0,
		        eager ? " and compile" : "", t2 - t1, now() - t2);
		qbemir_sljit_stats(q, &made, &refused, &ms);
		if (made + refused)
			fprintf(stderr, "qbemir-run: sljit compiled %zu functions (MIR %zu) in %.3f ms (in translate)\n", made,
			        refused, ms);
		qbemir_tier_stats(q, &made, &ms);
		if (made)
			fprintf(stderr, "qbemir-run: tiering compiled %zu functions with MIR in %.3f ms (in run)\n", made, ms);
		size_t entered;
		qbemir_osr_stats(q, &made, &refused, &entered, &ms);
		if (made + refused)
			fprintf(stderr, "qbemir-run: on-stack replacement made %zu continuations (%zu refused) in %.3f ms, "
			        "entered %zu times (in run)\n", made, refused, ms, entered);
		size_t dev, ver;
		qbemir_prof_stats(q, &made, &refused, &dev, &ver);
		if (made + dev + ver)
			fprintf(stderr, "qbemir-run: profile: %zu calls inlined in %zu tiered functions, %zu indirect calls test for "
			        "their target, %zu versions for an argument's value\n", made, refused, dev, ver);
	}
	/* not qbemir_free: the program's static destructors (atexit, __cxa_atexit) run after this, in its code */
	exit(rc);
}
