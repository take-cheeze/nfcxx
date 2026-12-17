// EXIT: 1
// DIAG: uninitialized: u
// A function that returns true after a failed inner call, or a disjunction of its result: no success summary.
struct T { int a; };
bool inner(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
bool outer(int in, T *out) { return inner(in, out) || in > 4; }
int use(int in) {
  T u;
  if (outer(in, &u)) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
