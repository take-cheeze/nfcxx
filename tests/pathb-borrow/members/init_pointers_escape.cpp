// The same return by value, but the constructor binds the pointer member to a local of the function: the pointer is the
// one the into effect names, not memory no local reaches, so storing it in the caller's buffer would let the local's
// address escape: still refused.
// EXIT: 3
// DIAG: refused: into effects require one known local place
// ALL: 3
struct Holder {
  int *p;
  int n;
  Holder(int *q) : p(q), n(0) {}
  Holder(Holder &&o) : p(o.p), n(o.n) { o.p = nullptr; }
};
Holder make() {
  int x = 1;
  Holder h(&x);
  return h;
}
int main() {
  Holder h = make();
  return h.n;
}
