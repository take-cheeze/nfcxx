// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// A facet's id is a static object: the contract of _M_id() takes external memory only, so an id in a local is refused.
#include <locale>
int main() {
  std::locale::id i;
  return i._M_id() != 0 ? 0 : 1;
}
