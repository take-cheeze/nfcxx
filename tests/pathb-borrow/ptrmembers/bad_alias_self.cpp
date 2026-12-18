// The member points into the object itself, and the method writes both: the pointee overlaps the object argument.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct S {
  long n;
  long *p;
  void f() { n = 1; *p = 2; }
};
int main() {
  S s;
  s.n = 0;
  s.p = &s.n;
  s.f();
  return (int)s.n;
}
