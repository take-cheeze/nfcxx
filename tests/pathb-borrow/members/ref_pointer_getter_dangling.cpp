// The pointer a getter read through its reference argument is the caller's: one into a local that ended is reported.
// EXIT: 1
// DIAG: use-after-scope: n
// ALL: 1
struct N { int v; };
N *get(N *&q) { return q; }
int main() {
  N *r;
  { N n{1}; N *p = &n; r = get(p); }
  return r->v;
}
