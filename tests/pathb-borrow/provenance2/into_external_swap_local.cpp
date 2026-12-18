// A swap of a local struct's pointer with a heap object's: the heap object would keep the address of the local past its scope.
// The swap's summary has an into effect for each side; the one into the heap object stores a local's pointer, so it is refused.
// EXIT: 3
// DIAG: refused: into effects require one known local place
// ALL: 3
struct S { int *p; };
void swap_p(S &a, S &b) {
  int *t = a.p;
  a.p = b.p;
  b.p = t;
}
int main() {
  S *h = new S{nullptr};
  {
    int x = 1;
    S l{&x};
    swap_p(l, *h);
  }
  delete h;
  return 0;
}
