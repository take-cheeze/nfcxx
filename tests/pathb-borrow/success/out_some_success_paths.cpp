// EXIT: 1
// DIAG: uninitialized: u
// One of the paths that return true does not write the object: no success summary (the inferred mode is write).
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  if (in == 0) return true;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  if (parse(in, &u)) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
