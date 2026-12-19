// EXIT: 0
// DIAG: (init (struct "T"))
// An out-parameter written on every path, failure too: the plain init summary verifies, and is preferred, so the
// caller may ignore the result.
struct T { int a; };
bool parse(int in, T *out) {
  out->a = in;
  return in > 0;
}
int use(int in) {
  T u;
  parse(in, &u);
  return u.a;
}
int main() { return use(1) > 100; }
