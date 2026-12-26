// CLEAN
/* The cleanup of a variable runs before its scope ends at a break or continue: with -fsanitize=address the read in it is one of a live variable. */
#include <stdio.h>
static void e(int *p) { printf("%d ", *p); }
int main(void) {
  for (int i = 0; i < 3; i++) { int x __attribute__((cleanup(e))) = i; int *p = &x; if (*p == 1) continue; if (*p == 2) break; }
  switch (1) { case 1: { int y __attribute__((cleanup(e))) = 7; int *q = &y; (*q)++; break; } }
  puts("");
  return 0;
}
