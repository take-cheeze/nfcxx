// A pointer to const is only read: the caller's pointee is shared, and a write through it is not summarized.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct C { const int *p; void clobber() { *const_cast<int *>(p) = 1; } };
int main() {
  int x = 0;
  C c{&x};
  c.clobber();
  return x;
}
