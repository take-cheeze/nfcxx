// EXIT: 0
// DIAG: ok: local lifetime checks passed
#include <string>
#include <vector>
int main() {
  std::vector<std::string> v;
  std::string s = "abc";
  v.push_back(s);
  v.push_back(std::string("x"));
  v.emplace_back(std::move(s));
  return v.size() == 3 ? 0 : 1;
}
