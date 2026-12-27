// EXPECT: 0
// A difference that is compared with the number taken away: `sub` has set the flags of a comparison of the operands, not of this one
__attribute__((noinline)) int below(long long a, long long b) { long long d = a - b; if (b > d) return 1; return d == 7 ? 2 : 0; }
__attribute__((noinline)) int above(unsigned a, unsigned b) { unsigned d = a - b; if (d > b) return 1; return d == 7 ? 2 : 0; }
__attribute__((noinline)) int same(int a, int b) { int d = a - b; if (d == b) return 1; return d == 7 ? 2 : 0; }
__attribute__((noinline)) int operands(int a, int b) { int d = a - b; if (a < b) return d; return d + 100; }
int main() {
  if (below(10, 6) != 1 || below(10, 3) != 2 || below(3, 5) != 1 || below(20, 5) != 0) return 1;
  if (above(10, 6) != 0 || above(20, 5) != 1 || above(3, 5) != 1 || above(17, 10) != 2) return 2;
  if (same(10, 5) != 1 || same(5, 5) != 0 || same(12, 5) != 2) return 3;
  if (operands(3, 5) != -2 || operands(5, 3) != 102) return 4;
  return 0;
}
