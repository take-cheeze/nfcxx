// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// A pointer element that points to a local would dangle once the local ends: refused.
#include <vector>
struct GCObject { int v; };
int main() {
  std::vector<GCObject *> v;
  GCObject o{1};
  v.push_back(&o);
  return 0;
}
