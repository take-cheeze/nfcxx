// EXIT: 1
// DIAG: g: inactive-loan
// CONTRACT: (call-effects "g" (returns int) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE")) (value unsigned_int) (value unsigned_int)))
// p keeps the element i names before the loop; v[i + 1] in the loop names it again after --i.
#include <vector>
extern "C" int g(std::vector<int> &v, unsigned i, unsigned n) {
  int *p = &v[i];
  while (n-- > 0) {
    --i;
    int *q = &v[i + 1];
    *q = 1;
  }
  return *p;
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return g(v, 1, 1);
}
