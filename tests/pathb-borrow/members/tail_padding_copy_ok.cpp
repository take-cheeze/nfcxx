// Copies of a base whose tail padding a derived class reuses (B has a base class, so it is not a POD of the ABI; D::y is at
// offset 12 of 16). The front end copies sizeof(B) bytes out of an lvalue of B and into a return slot, and 12 bytes in an
// assignment through a B *: all three are within the 12 bytes that a B behind a pointer is, and none unsets or needs D::y.
// A D sliced into a B (`B t = d;`) is a copy of 16 bytes too, of which the last 4 go to t's padding: it is no read of D::y,
// so the reference to it that main holds across the copy is no conflict.
// EXIT: 0
// ALL: 0
struct A { void *p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
int first(const B *b) { B t = *b; return t.x; }
B slice(const D &d) { return d; }
B make() { B b; b.p = 0; b.x = 1; return b; }
void assign(B *o, const D &d) { *o = d; }
int &pick(D &d) { return d.y; }
int main() {
  D d;
  d.p = 0;
  d.x = 4;
  d.y = 1;
  int &r = pick(d);
  B t = d;
  r += 1;
  B b = slice(d);
  B c;
  assign(&c, d);
  const B &q = d;
  B e = q;
  B m = make();
  return first(&d) + b.x + c.x + e.x + m.x + t.x + d.y - 23;
}
