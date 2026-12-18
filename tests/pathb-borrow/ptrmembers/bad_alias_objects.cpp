// Two objects whose members point to the same local, one of them written through.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct H {
  int *p;
  int rd() const { return *p; }
  void wr(H &o) const { *p = 1; *o.p = 2; }
};
int main() {
  int n = 0;
  H h{&n}, g{&n};
  h.wr(g);
  return n;
}
