// EXIT: 1
// DIAG: uninitialized: u
// The returned value is computed, not a constant or a test of a success call: it may be true where nothing was written.
struct T { int a; };
bool parse(int in, T *out) {
  if (in > 0) out->a = in;
  return in > 5;
}
int use(int in) {
  T u;
  if (parse(in, &u)) return u.a;
  return 0;
}
int main() { return use(1) > 100; }
