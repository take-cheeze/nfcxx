// EXPECT: 42
// throws through frames with cleanups, noexcept callees and live callee-saved registers
struct G { int *p; ~G() { ++*p; } };
int drops;
__attribute__((noinline)) void thrower(int x) { if (x > 2) throw x; }
__attribute__((noinline)) void mid(int x) { thrower(x); }
__attribute__((noinline)) int leaf(int a, int b) noexcept { return a * b; }
__attribute__((noinline)) void mid2(int x) { G g{&drops}; int v[8]; for (int i = 0; i < 8; i++) v[i] = leaf(i, x); mid(x + v[1] - x); }
int main() {
  int got = 0;
  for (int i = 0; i < 6; i++) {
    int a = i * 11, b = i * 13, c = i + 7;
    try { mid2(i); got += a + b + c; } catch (int e) { got += e * 100 + a + b + c; }
  }
  return got == 1617 && drops == 6 ? 42 : got & 0x3f;
}
