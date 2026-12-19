// EXIT: 1
// DIAG: f: inactive-loan
// CONTRACT: (call-effects "f" (returns int) (nothrow) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE")) (value unsigned_int) (value unsigned_int)))
// Two dynamic indices that are not provably different (a vector through a reference parameter).
#include <vector>
static int use(int &a, int &b) { return a + b; }
extern "C" int f(std::vector<int> &v, unsigned i, unsigned j) { int &a = v[i]; int &b = v[j]; return use(a, b); }
int main() {
  std::vector<int> v;
  v.push_back(1);
  return f(v, 0, 1);
}
