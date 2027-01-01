int add(int a, int b) { return a + b; }
int negate(int a) { return -a; }
int quot(int a, int b) { return a / b; }
int rest(int a, int b) { return a % b; }
unsigned squares(unsigned short x) { return x * x; }
int shift(int a, int n) { return a << n; }
int positive(int a) {
  if (a > 0) return 1;
}
int never(int a) {
  if (a) __builtin_unreachable();
  return a;
}
int next(int a) { return ++a; }
int scale(int a, int b) {
  a *= b;
  return a;
}
short narrow(short s) {
  ++s;
  s += 30000;
  return s;
}
