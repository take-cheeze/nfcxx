// A member that took the pointer of a reference argument holds the caller's pointer: the object outlives what it points to.
// EXIT: 1
// DIAG: use-after-scope: n
// ALL: 1
struct N { int v; };
struct H { N *p; H(N *&q) : p(q) {} };
int main() {
  N m{2};
  N *q = &m;
  H keep(q);
  { N n{1}; N *p = &n; H h(p); keep = h; }
  return keep.p->v;
}
