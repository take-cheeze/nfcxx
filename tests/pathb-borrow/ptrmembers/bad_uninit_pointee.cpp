// The member points to a local that was never written: the callee reads uninitialized bytes.
// EXIT: 1
// DIAG: uninitialized: x
// ALL: 1
struct Box { int *p; long n; int get() const { return *p; } };
int main() {
  int x;
  Box b{&x, 1};
  return b.get();
}
