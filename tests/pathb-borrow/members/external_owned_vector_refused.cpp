// An inferred external argument is one the callee may keep (set stores it into an external field). Memory that a local owns (a
// vector's elements) ends with that local, and nothing ties the kept pointer to it: `v.o` is read after `a` freed it. The
// call is refused. (A declared external argument takes owned memory, external_owned_declared_ok.cpp, and so does an inferred one
// that the body only passes on to such callees, external_owned_passed_ok.cpp.)
// EXIT: 3
// DIAG: refused: external-only call argument that the callee may keep names memory a place owns
// ALL: 3
#include <vector>
struct G { int x; };
struct V { [[nfcxx::external]] G *o; };
void set(V &v, G *g) { v.o = g; }
int main() {
  V v;
  { std::vector<G> a(3); set(v, a.data()); }
  return v.o->x;
}
