// EXPECT: 42
// variable length arrays, which the front end allocates through __vla_alloc (lib/csky/vla.c)
#include <string.h>
__attribute__((noinline)) int sum(int n) {
  char a[n];
  int s = 0;
  memset(a, 1, (size_t)n);
  for (int i = 0; i < n; i++) s += a[i];
  return s;
}
int main(void) {
  int s = 0;
  for (int i = 1; i <= 2000; i++) s += sum(i % 100 + 1);
  return s == 101000 ? 42 : 1;
}
