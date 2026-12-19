/* newlib stubs over Linux syscalls (asm-generic numbers) */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

long __csky_syscall(long, long, long, long);

static long sys(long n, long a, long b, long c)
{
	long r = __csky_syscall(n, a, b, c);
	if (r < 0 && r > -4096) {
		errno = -r;
		return -1;
	}
	return r;
}

int write(int fd, const void *p, int n) { return sys(64, fd, (long)p, n); }
int read(int fd, void *p, int n) { return sys(63, fd, (long)p, n); }
int close(int fd) { (void)fd; return 0; }
long lseek(int fd, long o, int w) { (void)fd; (void)o; (void)w; errno = ESPIPE; return -1; }
int fstat(int fd, struct stat *st) { (void)fd; memset(st, 0, sizeof *st); st->st_mode = S_IFCHR; return 0; }
int isatty(int fd) { return fd < 3; }
int getpid(void) { return 1; }
int kill(int p, int s) { (void)p; __csky_syscall(94, 128 + s, 0, 0); return 0; }
void _exit(int s) { for (;;) __csky_syscall(94, s, 0, 0); }

/* a fixed heap: qemu-user refuses to grow brk after this link layout */
static char heap[16 << 20] __attribute__((aligned(16)));

void *sbrk(int n)
{
	static int used;
	if (used + n > (int)sizeof heap || used + n < 0) {
		errno = ENOMEM;
		return (void *)-1;
	}
	used += n;
	return heap + used - n;
}
