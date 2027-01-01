// The by-value copy of a derived object's base (byval_base_ok.cpp) is a read of the object it is made from: one whose scope has
// ended is still reported at the call.
// EXIT: 1
// DIAG: main: use-after-scope: d
// ALL: 1
struct A { void *p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
int k(B b) { return b.x; }
int main() {
  D *q;
  {
    D d;
    d.p = 0;
    d.x = 1;
    d.y = 2;
    q = &d;
  }
  return k(*q) - 1;
}
