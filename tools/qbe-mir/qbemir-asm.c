/* A unit's assembly text to an object file's bytes, for the object loaders (qbemir-elf.c, qbemir-macho.c): by
   tools/qbe-as in process, or by the system's compiler. */
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "qbemir-elf.h"

void
asm_err(char *err, size_t nerr, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, nerr, fmt, ap);
	va_end(ap);
}

static unsigned char *
readall(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	unsigned char *b = 0;
	long sz = 0;

	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 && (b = malloc(sz))
	    && fread(b, 1, sz, f) != (size_t)sz) {
		free(b);
		b = 0;
	}
	if (b)
		*n = (size_t)sz;
	fclose(f);
	return b;
}

/* The text's object from tools/qbe-as, in process, or 0: the caller runs cc. QBEMIR_AS=gas turns it off. The library is
   its own shared object, loaded when there is asm to assemble, so that hosts link no C++ (QBEMIR_AS_LIB: where
   scripts/setup-qbe-mir.sh put it; not on a target it does not assemble for). */
#ifdef QBEMIR_AS_LIB
#include "../qbe-as/libqbe-as.h"

static QbeAsObject ownas;

static void
ownas_open(void)
{
	const char *as = getenv("QBEMIR_AS");
	void *h;

	if (as && strcmp(as, "gas") == 0)
		return;
	if ((h = dlopen(QBEMIR_AS_LIB, RTLD_NOW | RTLD_LOCAL)))
		ownas = (QbeAsObject)dlsym(h, "qbe_as_object");
}

static unsigned char *
own_assemble(const char *text, size_t len, size_t *n)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	const char *dbg = getenv("QBEMIR_AS_DEBUG");
	char why[512] = "libqbe-as.so is not loaded";
	unsigned char *b;

	pthread_once(&once, ownas_open);
	b = ownas ? ownas(text, len, "inline asm", n, why, sizeof why) : 0;
	if (dbg && *dbg == '1')
		fprintf(stderr, "qbemir: inline asm: %s%s\n", b ? "qbe-as" : "cc: ", b ? "" : why);
	return b;
}
#else
static unsigned char *own_assemble(const char *text, size_t len, size_t *n) { (void)text, (void)len, (void)n; return 0; }
#endif

/* the text's object: the cache's, qbe-as's (made as fast as a file is read, so not kept), or cc -c's; or 0 with the
   assembler's first message in err */
unsigned char *
asm_assemble(const char *text, size_t len, const char *cachedir, size_t *n, char *err, size_t nerr)
{
	uint64_t h = 0xcbf29ce484222325ull;   /* the text's hash, the name in the cache */
	char src[4096], obj[4096], keep[4096], msg[512];
	const char *dir = cachedir;
	unsigned char *b;
	int fd, pfd[2], st;
	ssize_t got = 0, r;
	pid_t pid;

	for (size_t i = 0; i < len; i++)
		h = (h ^ (unsigned char)text[i]) * 0x100000001b3ull;
	if (cachedir) {
		snprintf(keep, sizeof keep, "%s/asm-%016llx.o", cachedir, (unsigned long long)h);
		if ((b = readall(keep, n)))
			return b;
	}
	if ((b = own_assemble(text, len, n)))
		return b;
	if (!dir && !(dir = getenv("TMPDIR")))
		dir = "/tmp";
	snprintf(src, sizeof src, "%s/qbemir-asm-XXXXXX.s", dir);
	if ((fd = mkstemps(src, 2)) < 0) {
		asm_err(err, nerr, "inline asm: cannot make a file in %s: %s", dir, strerror(errno));
		return 0;
	}
	if (write(fd, text, len) != (ssize_t)len || write(fd, "\n", 1) != 1) {
		close(fd);
		unlink(src);
		asm_err(err, nerr, "inline asm: cannot write %s", src);
		return 0;
	}
	close(fd);
	snprintf(obj, sizeof obj, "%.*s.o", (int)strlen(src) - 2, src);
	if (pipe(pfd) != 0 || (pid = fork()) < 0) {
		unlink(src);
		asm_err(err, nerr, "inline asm: cannot run the assembler");
		return 0;
	}
	if (pid == 0) {
		dup2(pfd[1], 1);
		dup2(pfd[1], 2);
		close(pfd[0]);
		close(pfd[1]);
		/* $CC may be several words (ccache cc) */
		char cmd[256];
		snprintf(cmd, sizeof cmd, "exec ${CC:-cc} %s -c -x assembler -o \"$1\" \"$2\"", qarch_asm_cc);
		execl("/bin/sh", "sh", "-c", cmd, "sh", obj, src, (char *)0);
		_exit(127);
	}
	close(pfd[1]);
	while (got < (ssize_t)sizeof msg - 1 && (r = read(pfd[0], msg + got, sizeof msg - 1 - got)) > 0)
		got += r;
	msg[got] = 0;
	while (read(pfd[0], keep, sizeof keep) > 0)
		;
	close(pfd[0]);
	waitpid(pid, &st, 0);
	unlink(src);
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || !(b = readall(obj, n))) {
		unlink(obj);
		if (got && msg[got - 1] == '\n')
			msg[got - 1] = 0;
		asm_err(err, nerr, "inline asm: the assembler failed: %s", *msg ? msg : "(no message)");
		return 0;
	}
	if (cachedir) {   /* kept for the next run: the same text makes the same object */
		snprintf(keep, sizeof keep, "%s/asm-%016llx.o", cachedir, (unsigned long long)h);
		if (rename(obj, keep) != 0)
			unlink(obj);
	} else
		unlink(obj);
	return b;
}
