// EXIT: 0
// DIAG: (success nonzero)
// A function that returns what another success function returned (or that, and a test of the object it filled)
// is itself a success function: the success flag follows the returned register.
struct T { int a; };
bool inner(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
bool outer(int in, T *out) { return inner(in, out); }
bool checked(int in, T *out) { return inner(in, out) && out->a > 2; }
int use(int in) {
  T u;
  if (outer(in, &u)) return u.a;
  return 0;
}
int use2(int in) {
  T u;
  if (checked(in, &u)) return u.a;
  return 0;
}
int main() { return use(1) + use2(2) > 100; }
