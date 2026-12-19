// EXIT: 1
// DIAG: uninitialized: u
// The result of a success function is ignored: the object is not known to be written.
struct T { int a; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  parse(in, &u);
  return u.a;
}
int main() { return use(1) > 100; }
