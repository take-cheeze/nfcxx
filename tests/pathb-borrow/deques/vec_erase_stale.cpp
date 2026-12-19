// EXIT: 1
// DIAG: inactive-loan
// The iterator passed to erase is invalid afterwards: a use of it (or of a copy) is reported.
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(1);
  auto it = v.begin();
  v.erase(it);
  return *it;
}
