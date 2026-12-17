// EXIT: 1
// DIAG: uninitialized: u
// After ||, the then arm is reached where the call failed too.
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  if (parse(in, &u) || in > 3) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
