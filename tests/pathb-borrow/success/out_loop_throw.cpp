// EXIT: 0
// DIAG: (success nonzero)
// A loop, an early return before any write, and a throwing failure path: the object is written before the return
// of true on every path, and the exception leaves the caller's object as it was.
struct T { int a; };
bool search(const int *v, int n, int key, T *out) {
  if (v == nullptr) return false;
  for (int i = 0; i < n; ++i) {
    if (v[i] == key) {
      out->a = i;
      return true;
    }
  }
  if (n < 0) throw 1;
  return false;
}
int use(const int *v, int n) {
  T u;
  if (search(v, n, 3, &u)) return u.a;
  return -1;
}
int main() { int v[3] = {1, 2, 3}; return use(v, 3) > 100; }
