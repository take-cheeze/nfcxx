// A function that uses nothing but a base of its argument has a summary of that base: `through(D &)` passes its argument by value
// to `k(B)`, which copies the B of it, so through needs the B's bytes only, (read (struct "B")). Before, its summary read the whole
// D, and a caller whose D::y was unset got a false `uninitialized: d`. The same for a base that is smaller than the object (P in
// Q), for a base passed on by reference (R in S, without a cast) and for the base of a base (P in T). A function that writes the
// base only (reset) is a write of the base: the reference to S::y that main holds across the call is no conflict.
// B has a base class, so it is not a POD of the ABI and D::y lies in its tail padding, at offset 12 of 16.
// EXIT: 0
// ALL: 0
struct A { void *p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
struct P { int a; };
struct Q : P {
  int y;
  int z;
};
struct T : Q {
  int w;
};
struct R { int a; int b; };
struct S : R {
  long y;
};
int k(B b) { return b.x; }
int kp(P p) { return p.a; }
int kr(const R &r) { return r.a + r.b; }
void set(R &r) { r.a = 3; }
long &pick(S &s) { return s.y; }
int through(D &d) { return k(d); }
int through_p(Q &q) { return kp(q); }
int through_t(T &t) { return kp(t); }
int through_r(S &s) { return kr(s); }
void reset(S &s) { set(s); }
int main() {
  D d;
  d.p = 0;
  d.x = 1;
  Q q;
  q.a = 2;
  T t;
  t.a = 6;
  S s;
  s.a = 3;
  s.b = 4;
  int v = through(d) + through_p(q) + through_t(t) + through_r(s);
  s.y = 1;
  long &keep = pick(s);
  reset(s);
  keep += 1;
  return v + (int)s.y - 18;
}
