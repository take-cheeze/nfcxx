// A constructor-like function binds a pointer member to its argument; for a heap object the member would keep the address of a
// local past the call: refused, not accepted.
// EXIT: 3
// DIAG: refused: into effects require one known local place
// ALL: 3
struct S { int *p; };
void bind(S *s, int *q) { s->p = q; }
int main() {
  int x = 1;
  S *s = new S{nullptr};
  bind(s, &x);
  delete s;
  return 0;
}
