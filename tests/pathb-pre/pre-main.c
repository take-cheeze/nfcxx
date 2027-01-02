#include <stdio.h>
long joiner(long, long, void *, void *, int);
long armuse(long, long, void *, void *, int);
int main(void) {
  long p = 0, q = 0;
  long r1 = joiner(6, 7, &p, &q, -1);
  long r2 = joiner(6, 7, &p, &q, 1);
  long a1 = armuse(6, 7, &p, &q, -1);
  long a2 = armuse(6, 7, &p, &q, 1);
  // The word store of -1 is 4294967295; the join's mul is one, the arm's two.
  printf("joiner: %ld %ld; armuse: %ld %ld; stores: %ld %ld\n", r1, r2, a1, a2, p, q);
  return !(r1 == 42 && r2 == 42 && a1 == 43 && a2 == 43 && p == 4294967295L && q == 1);
}
