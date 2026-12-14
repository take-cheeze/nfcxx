// EXIT: 0
// Variadic tails accepted by the printf contract: scalars carry no provenance, literal strings and globals are
// external memory. The format is external (a literal).
#include <stdio.h>
int g_count = 0;
int main() {
  int x = 3;
  double d = 2.5;
  printf("value %d %f\n", x, d);
  printf("literal\n");
  printf("%s\n", "external string");
  printf("%n", &g_count);
  printf("%p %u\n", (void *)&g_count, (unsigned)x);
  return x - 3;
}
