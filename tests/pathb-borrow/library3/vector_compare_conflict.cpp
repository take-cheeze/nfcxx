// EXIT: 1
// DIAG: loan-conflict
// operator== reads both vectors, so it conflicts with the exclusive loan a live non-const begin() iterator holds.
#include <vector>
static int f() {
  std::vector<int> a, b;
  a.push_back(1);
  std::vector<int>::iterator it = a.begin();
  bool same = a == b;
  return *it + (same ? 1 : 0);
}
int main() { return f() > 100 ? 1 : 0; }
