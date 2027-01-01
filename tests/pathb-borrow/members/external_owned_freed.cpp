// One that the body passes on to operator delete is `(passed K exclusive)`: memory that a place owns needs its owner's loan
// exclusively, so a reference to an element that is used afterwards conflicts.
// EXIT: 1
// DIAG: loan-conflict: v
// ALL: 1
#include <vector>
struct G { int x; };
void drop(G *g) { ::operator delete(g); }
int main() {
  std::vector<G> v(2);
  G &r = v[0];
  drop(v.data());
  return r.x;
}
