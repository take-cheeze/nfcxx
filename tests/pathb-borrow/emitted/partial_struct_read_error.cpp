// A plain function (not a constructor or destructor) that reads a member left uninitialized is still an error.
// EXIT: 1
// DIAG: uninitialized: p
// ALL: 1
struct P { int x; int y; };
int rd(const P& p) { return p.x + p.y; }
int make() {
  P p;
  p.x = 1;
  return rd(p);
}
int main() { return make(); }
