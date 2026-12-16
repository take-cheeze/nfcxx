// EXIT: 1
// DIAG: loan-conflict
// std::sort permutes the elements through begin()'s exclusive loan, so a reference to an element that is still used after it
// conflicts with it.
#include <algorithm>
#include <vector>
static int f() {
  std::vector<int> v;
  v.push_back(2);
  v.push_back(1);
  int &first = v[0];
  std::sort(v.begin(), v.end());
  return first;
}
int main() { return f() > 100 ? 1 : 0; }
