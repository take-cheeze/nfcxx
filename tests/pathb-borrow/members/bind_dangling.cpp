// An object bound to a local cannot be used after the local's scope.
// EXIT: 1
// DIAG: use-after-scope: g
// ALL: 1
struct Buf { int n; int sum; };
struct Holder {
  const Buf &b;
  Holder(const Buf &x) : b(x) {}
  int get() const { return b.n; }
};
int main() {
  Buf outer{1, 2};
  Holder h(outer);
  Holder *keep = &h;
  {
    Buf inner{3, 4};
    Holder g(inner);
    keep = &g;
  }
  return keep->get() == 3 ? 0 : 1;
}
