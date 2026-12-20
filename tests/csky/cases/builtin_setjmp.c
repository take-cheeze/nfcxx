// EXPECT: 42
// __builtin_setjmp, __builtin_longjmp and __builtin_unwind_init: values held across the setjmp keep what they had
void *buf[5];
volatile int seed = 3;
__attribute__((noinline)) int mix(int a, int b) { return a * 31 + b; }
__attribute__((noinline)) void thrower(int d) {
  volatile int sink = mix(d, d + 1);
  if (sink != 0x12345678) __builtin_longjmp(buf, 1);
}
__attribute__((noinline)) int catcher(int x) {
  int a = seed + x, b = a * 7, c = b ^ 0x55, d = c + a, e = d * 3, f = e - b, g = f + c, h = g ^ d, i = h + 11, j = i * 5;
  if (__builtin_setjmp(buf) == 0) {
    thrower(mix(a, b) + mix(c, d));
    return -1;
  }
  return (a == 3 + x && b == a * 7 && c == (b ^ 0x55) && d == c + a && e == d * 3 && f == e - b && g == f + c &&
          h == (g ^ d) && i == h + 11 && j == i * 5) ? x + 1 : -100;
}
int main(void) {
  int p = seed, q = p * 9, r = q + 1, s = r * r, got = 0;
  for (int n = 0; n < 3; n++) got += catcher(n);
  __builtin_unwind_init();
  return got == 6 && p == 3 && q == 27 && r == 28 && s == 784 ? 42 : 1;
}
