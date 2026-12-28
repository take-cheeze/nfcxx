// EXPECT: 42
// A constant initializer of a class whose vtable pointer is ahead of a non-polymorphic base (and of one whose
// polymorphic base is declared after a plain one): the entries of the constant follow the layout, not the order of
// the base clause. Both a static object and value-initialization of a local and of a `new` expression.
struct Ref { int rc; constexpr Ref(int v = 7) : rc(v) {} };
struct Base : Ref {
  int m;
  constexpr Base() : Ref(5), m(11) {}
  virtual int f() const { return rc + m; }
};
struct Two { int a; constexpr Two() : a(3) {} };
struct D : Base, Two { D() = default; };
struct Plain { int p; constexpr Plain() : p(2) {} };
struct Poly { int q; constexpr Poly() : q(4) {} virtual int g() const { return q; } };
struct E : Plain, Poly { E() = default; };
static D sd;
static E se;
int main() {
  D l = D();
  static D st = D();
  D *h = new D();
  E le = E();
  E *he = new E();
  Base *bases[] = { &sd, &l, &st, h };
  int sum = 0;
  for (Base *b : bases) sum += b->f();                       // 4 * 16
  sum -= h->rc + h->m + h->a;                                // -19
  Poly *polys[] = { &se, &le, he };
  for (Poly *p : polys) sum += p->g();                       // +12
  sum -= se.p + le.p + he->p;                                // -6
  sum -= 9;
  delete h;
  delete he;
  return sum;                                                // 64 - 19 + 12 - 6 - 9
}
