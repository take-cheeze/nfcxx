// EXIT: 1
// DIAG: uninitialized: u
// Only part of the object is written on success.
struct T { int a; int b; };
bool parse(int in, T *out) {
  if (in < 0) return false;
  out->a = in;
  return true;
}
int use(int in) {
  T u;
  if (parse(in, &u)) return u.b;
  return 0;
}
int main() { return use(1) > 100; }
