// `new B(d)` copies sizeof(B) bytes out of d, as `new D(d)` would: the IR does not say which, and the bytes after B's data
// are D::y. With a live exclusive reference to y, a read of them would be a loan-conflict, which is false for the slice:
// the copy is refused, not reported. (Into a local B the copy is known to be the slice: tail_padding_copy_ok.cpp.)
// EXIT: 3
// DIAG: refused: copy of a class or of its base, whose tail padding holds a borrowed member
// ALL: 3
struct A { long p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
int &pick(D &d) { return d.y; }
int main() {
  D d;
  d.p = 0;
  d.x = 1;
  d.y = 2;
  int &r = pick(d);
  B *h = new B(d);
  r += 1;
  int v = h->x;
  delete h;
  return v + d.y - 4;
}
