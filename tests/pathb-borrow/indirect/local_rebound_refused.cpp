// EXIT: 3
// DIAG: refused: contracted calls require direct function symbols
// The pointer is stored twice: it is not known which object it names (here a Base or a Derived with another override).
struct Base {
  int x = 0;
  virtual int get() { return 1; }
  virtual ~Base() {}
};
struct Derived : Base {
  int get() override { return 2; }
};
int f(bool c) {
  Base b;
  Derived d;
  Base *p = &b;
  if (c) p = &d;
  return p->get();
}
[[nfcxx::unchecked]] int main() { return f(true) == 2 ? 0 : 1; }
