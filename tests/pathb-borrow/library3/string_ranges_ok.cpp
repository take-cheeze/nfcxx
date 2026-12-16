// EXIT: 0
// std::string built from a substring (str, pos, n), a (pointer, length) pair, a count and a character, and from a pair of
// vector or string iterators.
#include <string>
#include <vector>
static std::string build(const std::vector<char> &v, const std::string &s) {
  std::string a(v.begin(), v.end());
  std::string b(s, 1, 2);
  std::string c(s.begin(), s.end());
  std::string d(s.c_str(), s.size());
  std::string e(3, 'x');
  return a + b + c + d + e;
}
int main() {
  std::vector<char> v;
  v.push_back('a');
  return build(v, "xyz").size() > 100 ? 1 : 0;
}
