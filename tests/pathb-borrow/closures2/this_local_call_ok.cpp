// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A local [this, &x] closure called directly, and a recursive member function that builds one at every level.
struct C {
  int v = 1;
  int run() { int x = 4; auto f = [this, &x]() { return v + x; }; return f(); }
  int go(int n) { auto f = [this, n]() { return v + n; }; if (n > 0) return go(n - 1) + f(); return f(); }
};
int main() {
  C c;
  return c.run() + c.go(3);
}
