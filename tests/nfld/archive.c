/* archive members, weak references, common symbols, a large alignment, an IFUNC of the program and the linker's symbols */
#include <stdint.h>
#include <stdio.h>
extern int from_archive(void);
extern int weakly_wanted(void) __attribute__((weak));
extern int only_weak(void) __attribute__((weak));
extern int nowhere(void) __attribute__((weak));
int common_one;
int common_big[5000];
char aligned[100] __attribute__((aligned(4096)));
_Thread_local char tls_aligned[3] __attribute__((aligned(256))) = "ab";
_Thread_local int tls_zero;
extern char __ehdr_start[], _end[], __bss_start[], _etext[];
static int fast(void) { return 77; }
static int (*pick(void))(void) { return fast; }
int chosen(void) __attribute__((ifunc("pick")));
int (*pointer)(void) = chosen;
int main(void) {
  int sum = 0;
  for (int i = 0; i < 5000; i++) sum += common_big[i] + common_one;
  printf("%d %d %d %d\n", from_archive(), weakly_wanted(), only_weak ? only_weak() : -1, nowhere ? 1 : 0);
  printf("%d %d %d %s %d\n", sum, (int)((uintptr_t)aligned % 4096), (int)((uintptr_t)tls_aligned % 256), tls_aligned, tls_zero);
  printf("%d %d\n", chosen(), pointer()); /* (not whether they are equal: in a PIE of GNU ld they are not) */
  printf("%c%c%c %d\n", __ehdr_start[1], __ehdr_start[2], __ehdr_start[3],
         __ehdr_start < _etext && _etext < __bss_start && __bss_start < _end);
  return 0;
}
