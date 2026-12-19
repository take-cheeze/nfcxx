// EXIT: 1
// DIAG: uninitialized: u
// 0 is the success value of this int result: a nonzero result is the failure, so reading under a test that it is
// nonzero (or under the bare register) is reported.
struct T { int a; };
int read_t(int in, T *out) {
  if (in < 0) return -1;
  out->a = in;
  return 0;
}
int use(int in) {
  T u;
  if (read_t(in, &u)) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
