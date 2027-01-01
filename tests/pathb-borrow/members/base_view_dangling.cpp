// A summary of the base (base_view_ok.cpp) is still a read of the object: one whose scope has ended is reported at the call.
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
int through(D &d) { return k(d); }
int main() {
  D *q;
  {
    D d;
    d.p = 0;
    d.x = 1;
    q = &d;
  }
  return through(*q) - 1;
}
