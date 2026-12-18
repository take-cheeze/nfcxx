// A function that returns its by-value argument: the pointer it holds is copied into the result, (into 0 0 (loaded 1 0)).
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Cur { int *p; };
Cur id(Cur c) { return c; }
int main() {
  int x = 1;
  Cur r = id(Cur{&x});
  return *r.p - 1;
}
