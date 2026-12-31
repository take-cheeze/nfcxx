// A pointer to a member in the tail padding of a base still ends with its object.
// EXIT: 1
// DIAG: main: inactive-loan: &_Z4pickR1D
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
int &pick(D &d) { return d.y; }
int main() {
  D d;
  int *keep = &pick(d);
  {
    D e;
    e.set(2);
    keep = &pick(e);
  }
  return *keep - 3;
}
