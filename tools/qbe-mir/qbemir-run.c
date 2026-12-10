/* qbemir-run: run QBE IL in this process through qbemir (docs/notes/qbe-mir.md).

     qbemir-run [-O N] [--eager] [--dump] [--time] [--eh-terminate] [-l LIB]... [--driver FILE.c]... FILE.ssa... [-- ARG...]

   Each FILE.ssa is a unit of QBE IL; each --driver FILE.c a unit of C, compiled by MIR's c2mir into the same context
   (QBE's tests keep their C drivers this way). After linking, main(argc, argv) of any unit runs and its value is the
   exit status. --eager compiles every function at link time (the default compiles each on its first call); --dump
   prints the MIR of every unit on standard error; --time prints the time of each step on standard error; -l loads a
   shared library (-lstdc++, or a path) whose symbols the units then find through dlsym; --eh-terminate translates
   C++ functions with exception tables without them (an exception thrown through them ends the program). */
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
	if (!b || fread(b, 1, n, f) != (size_t)n) {
		fclose(f);
		free(b);
		return 0;
	}
	b[n] = 0;
	fclose(f);
	*len = n;
	return b;
}

int
main(int argc, char **argv)
{
	int opt = 2, eager = 0, dump = 0, tm = 0, ehterm = 0, a, rc;
	const char *il[256], *c[256];
	int nil = 0, nc = 0;
	double t0, t1, t2;
	QbeMir *q;
	int (*mainf)(int, char **);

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
		else if (strcmp(argv[a], "--eh-terminate") == 0)
			ehterm = 1;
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
			fprintf(stderr, "usage: qbemir-run [-O N] [--eager] [--dump] [--time] [--eh-terminate] [-l LIB]... [--driver FILE.c]... FILE.ssa... [-- ARG...]\n");
			return 2;
		} else if (nil < 256)
			il[nil++] = argv[a];
	}
	q = qbemir_new(opt);
	if (!q) {
		fprintf(stderr, "qbemir-run: MIR could not be set up\n");
		return 2;
	}
	qbemir_eh_terminate(q, ehterm);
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
	qbemir_init(q);
	mainf = (int (*)(int, char **))qbemir_sym(q, "main");
	if (!mainf) {
		fprintf(stderr, "qbemir-run: no main\n");
		return 3;
	}
	argv[a-1] = (char *)(nil ? il[0] : "qbemir-run");
	rc = mainf(argc - a + 1, argv + a - 1);
	fflush(stdout);
	if (tm)
		fprintf(stderr, "qbemir-run: translate %.2f ms, link%s %.2f ms, run %.2f ms\n", t1 - t0,
		        eager ? " and compile" : "", t2 - t1, now() - t2);
	/* not qbemir_free: the program's static destructors (atexit, __cxa_atexit) run after this, in its code */
	exit(rc);
}
