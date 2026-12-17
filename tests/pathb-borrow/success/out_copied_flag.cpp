// EXIT: 1
// DIAG: uninitialized: u
// The result copied into a local first: the success flag is not followed through the local, so the read is reported.
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  bool ok = parse(in, &u);
  if (ok) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
