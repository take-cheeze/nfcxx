// A pointer a by-value argument holds is stored into a heap object: the argument held the address of a local, so it is refused.
// EXIT: 3
// DIAG: refused: into effects require one known local place
// ALL: 3
struct S { int *p; };
void put(S *s, S c) { s->p = c.p; }
int main() {
  int x = 1;
  S *s = new S{nullptr};
  put(s, S{&x});
  delete s;
  return 0;
}
