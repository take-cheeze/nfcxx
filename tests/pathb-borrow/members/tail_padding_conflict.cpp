// A reference to a member of the base is still exclusive against a base method that writes the base, in such a class.
// EXIT: 1
// DIAG: loan-conflict
// ALL: 1
struct B {
  void *p;
  int x;
  B() : p(0), x(1) {}
  void set(int v) { x = v; }
};
struct D : B {
  int y;
  D() : y(3) {}
};
int &base_x(D &d) { return d.x; }
int main() {
  D d;
  int &r = base_x(d);
  d.set(5);
  return r - 5;
}
