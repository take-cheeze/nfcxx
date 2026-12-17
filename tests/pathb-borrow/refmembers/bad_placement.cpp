// A reference member of an external object is bound to a local by placement new: refused, so external objects never hold
// a local address.
// EXIT: 3
// DIAG: may escape a local address
// ALL: 3
#include <new>
struct Ref { int &r; int get() const { return r; } };
Ref *g_keep;
int f(Ref *out) {
  int n = 1;
  g_keep = out;
  new (out) Ref{n};
  return out->get();
}
