// EXIT: 1
// DIAG: loan-conflict
// An iterator of the vector used after push_back.
#include <vector>
int main() {
  std::vector<bool> v(4, true);
  auto it = v.begin();
  v.push_back(true);
  bool b = *it;
  return b;
}
