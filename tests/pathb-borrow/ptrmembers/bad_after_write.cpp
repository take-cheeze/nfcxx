// A call that writes the object may have rebound the member: its pointer is not known afterwards, so the next read through it is refused.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box {
  int *p;
  long n;
  void bump() { n++; }
  int get() const { return *p; }
};
int main() {
  int x = 1;
  Box b{&x, 1};
  b.bump();
  return b.get();
}
