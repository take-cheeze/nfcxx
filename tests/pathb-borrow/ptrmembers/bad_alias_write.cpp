// The method reads through the member while writing an argument, and the caller passes the member's own pointee as that argument.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box { int *p; long n; };
int two(const Box &b, int &w) { w = 1; return *b.p; }
int main() {
  int x = 1;
  Box b{&x, 1};
  return two(b, x);
}
