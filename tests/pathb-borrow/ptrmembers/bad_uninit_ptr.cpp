// The pointer member was never stored: the object is not initialized, which the call of a read argument needs.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box { int *p; long n; int get() const { return *p; } };
int main() {
  Box b;
  b.n = 1;
  return b.get();
}
