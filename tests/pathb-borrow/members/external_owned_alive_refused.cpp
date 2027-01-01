// The owner is still alive at the use here, which the kept pointer does not say (it is external memory once stored): the call is
// refused all the same, as the direct store `v.o = a.data()` is reported (external-field).
// EXIT: 3
// DIAG: refused: external-only call argument that the callee may keep names memory a place owns
// ALL: 3
#include <vector>
struct G { int x; };
struct V { [[nfcxx::external]] G *o; };
void set(V &v, G *g) { v.o = g; }
int main() {
  V v;
  std::vector<G> a(3);
  set(v, a.data());
  return v.o->x;
}
