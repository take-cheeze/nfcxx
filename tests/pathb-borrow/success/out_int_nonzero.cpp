// EXIT: 0
// DIAG: (returns int (success nonzero))
// An int result that is 1 on success and 0 on failure (like nfcr_f2i): (success nonzero).
struct T { int a; };
int conv(double d, T *out) {
  if (d < 0) return 0;
  out->a = (int)d;
  return 1;
}
int use(double d) {
  T u;
  if (conv(d, &u)) return u.a;
  return -1;
}
int main() { return use(2.0) > 100; }
