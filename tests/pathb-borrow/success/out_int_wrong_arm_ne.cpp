// EXIT: 1
// DIAG: uninitialized: u
// The same under (ne R 0): its then arm is the failure.
struct T { int a; };
int read_t(int in, T *out) {
  if (in < 0) return -1;
  out->a = in;
  return 0;
}
int use(int in) {
  T u;
  if (read_t(in, &u) != 0) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
