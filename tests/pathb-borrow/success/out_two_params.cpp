// EXIT: 0
// DIAG: (returns bool (success nonzero))
// Several out-parameters, all written on the success path.
struct T { int a; };
bool two(int in, T *x, int *y) {
  if (in < 0) return false;
  x->a = in;
  if (in == 0) return false;
  *y = in + 1;
  return true;
}
int use(int in) {
  T x;
  int y;
  if (two(in, &x, &y)) return x.a + y;
  return 0;
}
int main() { return use(1) > 100; }
