// A struct reached through a pointer parameter holds a reference member: the object the member refers to is external
// memory to the function (the caller's, or reached from a global), so a method reading through it is accepted even when
// the function has no summary (it keeps its argument in a global, which no noescape contract states).
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <vector>
struct Cur {
  const std::vector<int> &t;
  unsigned long p;
  int peek() const { return t[p]; }
  void adv() { p++; }
};
Cur *g_last;
int use(Cur *c) {
  g_last = c;
  c->adv();
  return c->peek();
}
