// A variable of a derived class passed by value to a parameter of its base class, where the base is at offset 0 and as large as
// the whole object (D::y is in B's tail padding, at offset 12 of 16; F::y in E's, where the ABI passes an E's second half in an
// SSE register and an F's in an integer one). The front end adjusts the lvalue instead of casting to the base, and the by-value
// temporary was typed as the derived class: the checker stopped with "by-value call argument disagrees with its effect contract",
// and E was passed as an F. The temporary is a B (an E) now. The call reads no D::y: the reference to it that main holds across
// the call is no conflict.
// EXIT: 0
// ALL: 0
struct A { void *p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
struct C { double d; };
struct E : C {
  float f;
};
struct F : E {
  int y;
};
struct V {
  V() : a(3) {}
  virtual ~V() {}
  int a;
};
struct W : V {
  W() : y(5) {}
  int y;
};
int &pick(D &d) { return d.y; }
int k(B b) { return b.x; }
int k2(B b, B c) { return b.x + c.x; }
float ke(E e) { return e.f + (float)e.d; }
int kv(V v) { return v.a; }
int through(D &d) { return k(d); }
int main() {
  D d;
  d.p = 0;
  d.x = 4;
  d.y = 1;
  int &r = pick(d);
  int v = k(d);
  r += 1;
  v += k2(d, d) + through(d);
  F f;
  f.d = 1.0;
  f.f = 2.5f;
  f.y = 7;
  W w;
  return v + d.y + (int)ke(f) + kv(w) + f.y + w.y - 36;
}
