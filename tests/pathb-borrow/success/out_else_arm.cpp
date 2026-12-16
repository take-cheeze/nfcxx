// EXIT: 1
// DIAG: uninitialized: u
// The failure arm reads the object.
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  if (parse(in, &u)) return 0;
  return u.a;
}
int main() { return use(1) > 100; }
