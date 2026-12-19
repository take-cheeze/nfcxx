// The method reads through the member and then rebinds it: the pointee read is not the one the member holds after the call, which a
// summary of the member cannot say, so the function gets no summary and its caller is refused.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box {
  int *p;
  long n;
  int swap_read(int *q) { int v = *p; p = q; return v; }
};
int main() {
  int x = 1, y = 2;
  Box b{&x, 1};
  return b.swap_read(&y);
}
