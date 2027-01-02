#include <stdint.h>
#include <stdio.h>
extern void u(int32_t *p, int32_t f, int32_t n);
int main(void) {
  int32_t a[32];
  int bad = 0;
  u(a, 0, 13);
  for (int i = 0; i < 13; i++) if (a[i] != i) bad++;
  u(a, 5, 20);
  for (int i = 5; i < 20; i++) if (a[i] != i) bad++;
  u(a, 0, 0); u(a, 3, 3); u(a, -1, 3);   /* empty: f >= n unsigned */
  printf("%s\n", bad ? "BAD" : "ok");
  return bad != 0;
}
