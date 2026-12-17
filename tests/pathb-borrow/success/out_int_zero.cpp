// EXIT: 0
// DIAG: (returns int (success zero))
// An int result that is 0 on success and nonzero on failure: (success zero), and the caller tests it against 0.
struct T { int a; int b; };
int read_t(int in, T *out) {
  if (in < 0) return -1;
  if (in == 0) return 2;
  out->a = in;
  out->b = in * 2;
  return 0;
}
int eq(int in) {
  T u;
  if (read_t(in, &u) == 0) return u.a;
  return 0;
}
int ne(int in) {
  T u;
  if (read_t(in, &u) != 0) return -1;
  return u.b;
}
int main() { return eq(1) + ne(2) > 100; }
