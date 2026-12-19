// EXIT: 3
// DIAG: contracted calls require direct function symbols
// The same through the pointer variable: a store through a pointer loaded from it can change the vptr too.
struct A { virtual int *get(int *p) { static int g = 0; (void)p; return &g; } virtual ~A() {} };
struct B : A { int *get(int *p) override { return p; } };
int f() {
  A a;
  B b;
  A *r = &a;
  *reinterpret_cast<void **>(r) = *reinterpret_cast<void **>(&b);
  int *q;
  { int local = 7; q = r->get(&local); }
  return *q;
}
[[nfcxx::unchecked]] int main() { return f(); }
