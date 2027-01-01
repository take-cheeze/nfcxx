#include <stdio.h>
int first(long b, int k) { return (int)b * 2 + k; }
int second(long b) { return (int)b + 100; }
long seen;
void third(long b, int k) { seen = b + k; }
int seven(long a, long b, long c, long d, long e, long f, long g) { return (int)(a + b + c + d + e + f + g); }
int pick(int, long), more(int, long), held(long), many(long), mixed(int, long);
void drop(long);
int main(void) {
  drop(41);
  int ok = pick(1, 5) == 11 && pick(0, 0) == 7 && pick(0, 5) == 105 && seen == 41 && more(3, 5) == 14 && held(5) != 0 && many(9) == 30 &&
           mixed(1, 5) == 115 && mixed(0, 5) == 105;
  puts(ok ? "ok values" : "FAIL values");
  return !ok;
}
