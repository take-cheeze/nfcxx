#include <omp.h>
#include <stdio.h>
int count = 1000;
static int next(void) {
  static int count = 5, other[2] = { 1, 2 };
#pragma omp threadprivate(count, other)
  other[1] += count;
  return ++count + other[0];
}
static int shared_one(void) {
  static int hits;
#pragma omp threadprivate(hits)
  int now;
  now = ++hits;
  return now;
}
int main(void) {
  int sum = 0, bad = 0;
#pragma omp parallel num_threads(4) reduction(+ : sum, bad)
  {
    int i, last = 0;
    for (i = 0; i < 100; i++) last = next();
    sum += last;
    shared_one(); shared_one();
    bad += shared_one() != 3;
  }
  printf("%d %d %d %d\n", sum, bad, count, shared_one());
  return 0;
}
