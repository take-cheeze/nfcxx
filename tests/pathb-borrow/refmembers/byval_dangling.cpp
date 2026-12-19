// A closure whose capture refers to a local that has ended is used by a call.
// EXIT: 1
// DIAG: use-after-scope: n
// ALL: 1
#include <vector>
template <class F>
static unsigned once(F f) { return f(1); }
int main() {
  unsigned *p;
  {
    unsigned n = 5;
    p = &n;
  }
  unsigned &r = *p;
  return (int)once([&](unsigned v) { return v + r; });
}
