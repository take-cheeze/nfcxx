// The base's summary (base_view_ok.cpp) is for a body that stays inside the base. One that also reads a member of the derived
// class is outside the base's bytes, so its summary reads the whole D, and a caller with D::y unset is reported.
// EXIT: 1
// DIAG: main: uninitialized: d
// ALL: 1
struct A { void *p; };
struct B : A {
  int x;
};
struct D : B {
  int y;
};
int k(B b) { return b.x; }
int through(D &d) { return k(d) + d.y; }
int main() {
  D d;
  d.p = 0;
  d.x = 1;
  return through(d) - 1;
}
