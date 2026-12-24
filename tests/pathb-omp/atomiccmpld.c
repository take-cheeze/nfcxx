// omp atomic compare on a long double: its bytes are compared, without the padding
#include <stdio.h>
#include <string.h>
long double ld;
int main(void)
{
  memset(&ld, 0xff, sizeof ld);
#pragma omp atomic write
  ld = 0.0L;
#pragma omp atomic compare
  ld = ld == -0.0L ? 5.0L : ld;
  printf("%Lg\n", ld);
#pragma omp atomic compare
  ld = ld == 0.0L ? 5.0L : ld;
  printf("%Lg\n", ld);
  return 0;
}
