// EXIT: 1
// DIAG: loan-conflict
// emplace_back may reallocate: a reference taken before it is invalid after (the vector is mutated through the call's write argument).
#include <string>
#include <utility>
#include <vector>
int main() {
  std::vector<std::pair<int, std::string>> v;
  v.emplace_back(1, "a");
  auto &r = v[0];
  v.emplace_back(2, "b");
  return r.first;
}
