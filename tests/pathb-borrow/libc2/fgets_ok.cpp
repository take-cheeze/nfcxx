// EXIT: 0
// fgets writes at most its count of bytes of the buffer: a weak update, so the buffer is zeroed first.
#include <stdio.h>
int main() {
  char line[64] = {0};
  FILE *f = fopen("x", "r");
  if (!f) return 1;
  char *g = fgets(line, sizeof line, f);
  fclose(f);
  return g ? line[0] : 2;
}
