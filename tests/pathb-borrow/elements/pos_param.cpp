// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The functions' contracts are declared, so their bodies are checked against them (an inferred summary of a function that only
// passes the vector on is external, which checks nothing).
// CONTRACT: (call-effects "consts" (returns void) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "neighbours" (returns void) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE")) (value unsigned_int)))
// CONTRACT: (call-effects "fields" (returns void) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorI1PSaIS0_EE"))))
// CONTRACT: (call-effects "bubble" (returns void) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE")) (value unsigned_int)))
// CONTRACT: (call-effects "sizes" (returns void) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE")) (value int)))
// A vector reached through a reference parameter: constant elements, i and i + 1, and elements of a struct type.
#include <vector>
struct P { int x; int y; };
static void sw(int &a, int &b) { int t = a; a = b; b = t; }
extern "C" void consts(std::vector<int> &v) {
  int &a = v[0];
  int &b = v[1];
  sw(a, b);
  sw(v[2], v[5]);
}
extern "C" void neighbours(std::vector<int> &v, unsigned i) {
  int &a = v[i];
  int &b = v[i + 1];
  int &c = v[i + 2];
  sw(a, b);
  sw(b, c);
}
extern "C" void fields(std::vector<P> &v) {
  P &a = v[0];
  P &b = v[1];
  a.x = b.y;
  b.x = a.y;
}
extern "C" void bubble(std::vector<int> &v, unsigned n) {
  for (unsigned i = 0; i + 1 < n; ++i)
    if (v[i] > v[i + 1]) sw(v[i], v[i + 1]);
}
extern "C" void sizes(std::vector<int> &v, int k) {
  sw(v[k], v[k + 1]);
  sw(v[k + 1], v[k + 3]);
}
int main() {
  std::vector<int> v;
  for (int i = 0; i < 8; i++) v.push_back(i);
  consts(v);
  neighbours(v, 1);
  sizes(v, 1);
  std::vector<P> p;
  p.push_back(P{1, 2});
  p.push_back(P{3, 4});
  fields(p);
  return 0;
}
