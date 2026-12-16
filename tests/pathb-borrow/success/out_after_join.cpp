// EXIT: 1
// DIAG: uninitialized: u
// The test does not guard the read: the paths join before it.
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  int r = 0;
  if (parse(in, &u)) r = 1;
  return r + u.a;
}
int main() { return use(1) > 100; }
