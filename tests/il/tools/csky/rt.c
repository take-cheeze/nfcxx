/* test/i386/rt.h over newlib */
#include <stdio.h>

static int nfail;

void rt_puts(const char *s) { fputs(s, stdout); }
void rt_putd(int v) { printf("%d", v); }

void rt_putx64(unsigned long long v)
{
	/* newlib here has no %llx */
	printf("%08lx%08lx", (unsigned long)(v >> 32), (unsigned long)v);
}

void rt_check(int ok, const char *what, int got, int want)
{
	if (ok)
		return;
	nfail++;
	printf("FAIL %s: got %d, want %d\n", what, got, want);
}

int rt_failed(void) { return nfail; }
