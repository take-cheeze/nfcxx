// A pointer handed over by reference: `N *get(N *&q)` returns the pointer the argument refers to, (loaded 0 0); a constructor
// `H(N *&q) : p(q)` and `std::pair<N *, N *>(x, y)` put it in a member, (into 0 OFF (loaded J 0)); `std::swap(a, b)` of two
// pointers gives each what the other held. No summary was found for these (`return with unknown pointer provenance`, `store of
// unknown pointer provenance into argument memory`), and every caller was refused.
// EXIT: 0
// DIAG: (returns void (into 0 0 (loaded 1 0 exact)) (into 1 0 (loaded 0 0 exact)))
// ALL: 0
#include <utility>
struct N { int v; };
N *get(N *&q) { return q; }
N *get_const(N *const &q) { return q; }
struct H { N *p; H(N *&q) : p(q) {} };
N *through(N *&q) { H h(q); return h.p; }
std::pair<N *, N *> both(N *const &x, N *const &y) { return std::pair<N *, N *>(x, y); }
void exchange(N *&a, N *&b) { std::swap(a, b); }
int main() {
  N n{1}, m{2};
  N *p = &n, *q = &m;
  exchange(p, q);
  std::pair<N *, N *> b = both(p, q);
  return get(p)->v + get_const(q)->v + through(p)->v + b.first->v + b.second->v == 9 ? 0 : 1;
}
