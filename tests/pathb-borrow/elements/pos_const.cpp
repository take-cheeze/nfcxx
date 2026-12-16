// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Shared (const) references behave as before: any number of them, of the same element too.
// CONTRACT: (call-effects "total" (returns int) (nothrow) (noescape) (closed) (args (read (struct "_ZSt6vectorIiSaIiEE"))))
#include <vector>
static int use(const int &a, const int &b) { return a + b; }
extern "C" int total(const std::vector<int> &v) {
  const int &a = v[0];
  const int &b = v[0];
  return use(a, b) + use(v[0], v[1]);
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return total(v);
}
