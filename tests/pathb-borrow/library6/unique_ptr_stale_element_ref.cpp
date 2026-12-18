// EXIT: 1
// DIAG: loan-conflict
// A reference to an element of a vector of unique_ptr that is used after push_back conflicts, as for any vector.
#include <memory>
#include <vector>
static int f() {
  std::vector<std::unique_ptr<int>> v;
  v.push_back(std::make_unique<int>(1));
  std::unique_ptr<int> &r = v[0];
  v.push_back(std::make_unique<int>(2));
  return *r;
}
int main() { return f(); }
