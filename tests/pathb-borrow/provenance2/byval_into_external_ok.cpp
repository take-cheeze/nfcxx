// The same store of a pointer a by-value argument holds, where the argument holds heap memory: accepted.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct S { int *p; };
void put(S *s, S c) { s->p = c.p; }
int main() {
  S *s = new S{nullptr};
  put(s, S{new int(1)});
  int r = *s->p - 1;
  delete s->p;
  delete s;
  return r;
}
