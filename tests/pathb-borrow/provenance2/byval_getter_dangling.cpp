// The same getter, whose result is used after the local its argument pointed to has gone out of scope.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
struct Cur { int *p; };
int *get(Cur c) { return c.p; }
int bad() {
  int *q;
  {
    int x = 1;
    q = get(Cur{&x});
  }
  return *q;
}
int main() { return bad(); }
