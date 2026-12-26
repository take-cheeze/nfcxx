// EXPECT: 0
// A value that is computed before a call whose callee is inlined with its try block, and used after it: it is still there on the way
// through the handler (it was 0 there). Also one that each arm of a condition sets, a long double, one made anew in each round of
// a loop, and one in a function with a handler of its own.
extern "C" int printf(const char *, ...);
__attribute__((noinline)) int id(int n) { return n; }
static int looped(int n) {
  int s = 0;
  for (int i = 0; i < n; i++) {
    try { throw i; } catch (int e) { s += e + 1; }
  }
  return s;
}
static int once(int n) {
  int s = 0;
  try { if (n) throw 1.5; s = 7; } catch (double) { s = 3; }
  return s;
}
__attribute__((noinline)) int run(int n) { return id(100) + looped(n) + id(5); }
__attribute__((noinline)) int two(int n) { return id(100) * 2 + once(n) + id(10) * once(0) + id(1000) + once(n); }
__attribute__((noinline)) double wide(double d, int n) { double x = d * 2; return x + once(n) + looped(n) + x; }
__attribute__((noinline)) int arms(int n) { return (n ? id(100) : 3) + looped(n) + (id(n) && id(n + 1) ? 1000 : 1); }
__attribute__((noinline)) long double half(int n) { return n * 0.5L; }
__attribute__((noinline)) long double extended(int n) { return half(n) + looped(n); }
__attribute__((noinline)) int rounds(int n) {
  int t = 0;
  for (int i = 0; i < n; i++) t += id(i * 10) + (i & 1 ? id(i) : looped(i)) + id(1) * looped(2);
  return t;
}
static int destroyed;
struct R { ~R() { destroyed++; } };
static int inner(int n) { R r; int s = looped(n); if (n > 2) throw n; return s; }
__attribute__((noinline)) int own(int n) {
  int t = id(4);
  try { t = id(7) + inner(n) + id(9); } catch (int k) { t += k * 100; }
  return t;
}
int main() {
  int bad = 0;
  if (run(2) != 108) { printf("run %d\n", run(2)); bad |= 1; }
  if (two(1) != 1276) { printf("two %d\n", two(1)); bad |= 2; }
  if (wide(1.25, 2) != 11) { printf("wide %g\n", wide(1.25, 2)); bad |= 4; }
  if (arms(2) != 1103 || arms(0) != 4) { printf("arms %d %d\n", arms(2), arms(0)); bad |= 8; }
  if (extended(2) != 4) { printf("extended %g\n", (double) extended(2)); bad |= 16; }
  if (rounds(4) != 79) { printf("rounds %d\n", rounds(4)); bad |= 32; }
  if (own(1) != 17 || own(3) != 304 || destroyed != 2) { printf("own %d %d\n", own(1), own(3)); bad |= 64; }
  return bad;
}
