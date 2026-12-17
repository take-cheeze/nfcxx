// Two heap objects swap their pointer members: the destination of each into effect is external memory, which holds external
// pointers only, so the call is accepted.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct S { int *p; };
void swap_p(S &a, S &b) {
  int *t = a.p;
  a.p = b.p;
  b.p = t;
}
int main() {
  S *a = new S{new int(1)};
  S *b = new S{new int(2)};
  swap_p(*a, *b);
  int r = *a->p - 2;
  delete a->p;
  delete b->p;
  delete a;
  delete b;
  return r;
}
