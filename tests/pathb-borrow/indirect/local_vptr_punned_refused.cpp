// EXIT: 3
// DIAG: contracted calls require direct function symbols
// The vtable pointer of the local `a` is overwritten through a punned store of its address, so `r->get` calls B::get, not A::get:
// a local whose address is used other than as a receiver is not known to be of its declared class.
struct A { virtual int *get(int *p) { static int g = 0; (void)p; return &g; } virtual ~A() {} };
struct B : A { int *get(int *p) override { return p; } };
int *run(A *r) {
  int *q;
  { int local = 7; q = r->get(&local); }
  return q;
}
int f() {
  A a;
  B b;
  A *r = &a;
  *reinterpret_cast<void **>(&a) = *reinterpret_cast<void **>(&b);
  return *run(r);
}
[[nfcxx::unchecked]] int main() { return f(); }
