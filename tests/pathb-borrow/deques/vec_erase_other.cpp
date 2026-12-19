// EXIT: 1
// DIAG: loan-conflict
// An iterator other than the one given to erase also conflicts with the mutation.
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  auto first = v.begin();
  v.erase(v.begin() + 1);
  return *first;
}
