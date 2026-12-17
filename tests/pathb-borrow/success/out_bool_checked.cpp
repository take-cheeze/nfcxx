// EXIT: 0
// DIAG: (returns bool (success nonzero))
// An out-parameter written exactly where the function returns true: the inferred summary is (init T) with
// (success nonzero), and the caller reads the object under a test of the result: directly, negated with an early
// return, through && and after ||.
struct T { int a; int b; };
bool parse(const int &in, T *out) {
  if (in < 0) return false;
  out->a = in;
  out->b = in + 1;
  return true;
}
int direct(int in) {
  T u;
  if (parse(in, &u)) return u.a;
  return 0;
}
int negated(int in) {
  T u;
  if (!parse(in, &u)) return -1;
  return u.b;
}
int both(int in) {
  T u;
  if (parse(in, &u) && u.a > 3) return u.b;
  return 0;
}
int either(int in) {
  T u;
  if (!parse(in, &u) || u.a < 0) return -1;
  return u.a + u.b;
}
int main() { return direct(1) + negated(2) + both(3) + either(4) > 100; }
