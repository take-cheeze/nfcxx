/* libqbe-as.so from a C host: the command's object for each FILE.s, from many threads at once; a refusal comes back as a
   message, and the next call works.   lib LIBQBE_AS.so FILE.s FILE.o [FILE.s FILE.o]... */
#include "../../tools/qbe-as/libqbe-as.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static QbeAsObject as;
static int nfile;
static struct File { const char *name; char *text, *obj; size_t ntext, nobj; } *file;
static int bad;

static char *
readall(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	char *b;
	if (!f || fseek(f, 0, SEEK_END) || !(b = malloc((*n = (size_t)ftell(f)) + 1))) {
		perror(path);
		exit(2);
	}
	rewind(f);
	if (fread(b, 1, *n, f) != *n)
		exit(2);
	fclose(f);
	return b;
}

static void *
run(void *arg)
{
	static const char junk[] = "\n\tfrobnicate %rax\n";
	(void)arg;
	for (int k = 0; k < 20; k++)
		for (int i = 0; i < nfile; i++) {
			char err[200] = "";
			size_t n = 0;
			unsigned char *o = as(file[i].text, file[i].ntext, file[i].name, &n, err, sizeof err);
			if (!o || n != file[i].nobj || memcmp(o, file[i].obj, n) != 0) {
				fprintf(stderr, "%s: %s\n", file[i].name, o ? "not the command's object" : err);
				__atomic_store_n(&bad, 1, __ATOMIC_RELAXED);
			}
			free(o);
			if (as(junk, sizeof junk - 1, "t", &n, err, sizeof err) || strncmp(err, "t:2: ", 5) != 0) {
				fprintf(stderr, "a refusal gives [%s]\n", err);
				__atomic_store_n(&bad, 1, __ATOMIC_RELAXED);
			}
		}
	return 0;
}

int
main(int argc, char **argv)
{
	pthread_t t[8];
	void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
	if (!h || !(as = (QbeAsObject)dlsym(h, "qbe_as_object"))) {
		fprintf(stderr, "%s\n", dlerror());
		return 2;
	}
	nfile = (argc - 2) / 2;
	file = calloc((size_t)nfile, sizeof *file);
	for (int i = 0; i < nfile; i++) {
		file[i].name = argv[2 + 2 * i];
		file[i].text = readall(argv[2 + 2 * i], &file[i].ntext);
		file[i].obj = readall(argv[3 + 2 * i], &file[i].nobj);
	}
	for (int i = 0; i < 8; i++)
		pthread_create(&t[i], 0, run, 0);
	for (int i = 0; i < 8; i++)
		pthread_join(t[i], 0);
	return bad;
}
