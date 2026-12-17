// EXIT: 1
// DIAG: uninitialized: u
// A throwing success function: an exception leaves the object as it was, so a handler that reads it is reported.
struct T { int a; };
bool search(int n, T *out) {
  if (n < 0) throw 1;
  if (n == 0) return false;
  out->a = n;
  return true;
}
int use(int n) {
  T u;
  try {
    if (search(n, &u)) return u.a;
  } catch (int) {
    return u.a;
  }
  return 0;
}
int main() { return use(1) > 100; }
