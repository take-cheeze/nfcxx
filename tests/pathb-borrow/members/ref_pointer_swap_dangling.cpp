// After a swap of two pointers the outer one holds what the inner one held: the address of a local that ends first.
// EXIT: 1
// DIAG: use-after-scope: c
// ALL: 1
#include <utility>
int main() {
  char g = 'a';
  char *o = &g;
  { char c = 'b'; char *p = &c; std::swap(o, p); }
  return *o;
}
