// A function that reads through a pointer its by-value argument holds gets no summary (the read is not described), so its caller
// is refused rather than accepted with an uninitialized read of x through the callee.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
struct Cur { int *p; };
int rd(Cur c) { return *c.p; }
int main() {
  int x;
  Cur c{&x};
  return rd(c);
}
