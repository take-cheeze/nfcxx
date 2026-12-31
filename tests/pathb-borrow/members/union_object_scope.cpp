// A pointer into a local that a union object held: the local ended, and the read through the union's reference result is reported.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
union Cell { long n; int *p; };
long &pick(Cell &c) { return c.n; }
int main() {
  Cell c;
  c.n = 0;
  int *r;
  { int x = 4; r = &x; pick(c) = 1; }
  return *r + (int)c.n;
}
