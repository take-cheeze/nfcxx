// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A deque of std::string: the elements are copies that own their characters.
#include <deque>
#include <string>
int main() {
  std::deque<std::string> d;
  std::string s = "abc";
  d.push_back(s);
  d.push_front(std::string("x"));
  d.emplace_back(std::move(s));
  const std::string &f = d.front();
  return f.size() == 1 ? 0 : 1;
}
