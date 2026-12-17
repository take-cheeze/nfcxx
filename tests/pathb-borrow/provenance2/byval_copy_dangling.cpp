// The copy keeps the caller's pointer, not external memory: a result used after the local ended is an error.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
struct Cur { int *p; };
Cur id(Cur c) { return c; }
int bad() {
  Cur r{nullptr};
  {
    int x = 1;
    r = id(Cur{&x});
  }
  return *r.p;
}
int main() { return bad(); }
