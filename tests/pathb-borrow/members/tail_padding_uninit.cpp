// A function that initializes the base writes the base's 12 bytes only: the member in its tail padding is still unset
// after it, and a read of it is reported. (B has a base class, so it is not a POD of the ABI and D::y is at offset 12.)
// EXIT: 1
// DIAG: main: uninitialized: d
// ALL: 1
struct A { void *p; };
struct B : A {
  int x;
  void init() { p = 0; x = 1; }
};
struct D : B {
  int y;
};
int get(const D &d) { return d.y; }
int main() {
  D d;
  d.init();
  return get(d) - 1;
}
