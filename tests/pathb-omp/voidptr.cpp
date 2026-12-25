// ++, -- and the steps of a loop on `void *`, whose elements have one byte in GNU C++.
#include <cstdio>
template <class T> int steps() {
  char b[8];
  int n = 0;
  for (T q = b; q < (T)(b + 5); ++q) n++;
  for (T q = b; q < (T)(b + 5); q++) n++;
  T q = b + 5;
  q--;
  --q;
  q += 2;
  return n * 10 + (int)((char *)q - b);
}
int main() {
  char b[40] = "";
  int n = 0;
#pragma omp parallel for reduction(+ : n) num_threads(3)
  for (void *q = (void *)b; q < (void *)(b + 40); q++) n += *(char *)q == 0;
  printf("%d %d %d\n", steps<void *>(), steps<const void *>(), n);
}
