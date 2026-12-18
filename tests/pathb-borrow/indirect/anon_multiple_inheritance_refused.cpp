// EXIT: 3
// DIAG: refused: contracted calls require direct function symbols
// A class derived from the closed class by multiple inheritance: its tables are not at the offsets a single-inheritance
// class's are, and the call is not resolved.
namespace {
struct A {
  virtual int f() = 0;
  virtual ~A() {}
};
struct B {
  virtual int g() { return 2; }
  virtual ~B() {}
};
struct C : B, A {
  int f() override { return 1; }
};
}  // namespace
int call(A *a) { return a->f(); }
[[nfcxx::unchecked]] int main() {
  C c;
  return call(&c) == 1 ? 0 : 1;
}
