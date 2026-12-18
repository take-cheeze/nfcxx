// EXIT: 0
// A vector of vectors of scalars (or strings): push_back of a vector moves a heap buffer, which holds no local address, so a
// std::vector<T> of plain T is plain for the copy and move modes.
#include <string>
#include <utility>
#include <vector>
static int f() {
  std::vector<std::vector<unsigned>> vv;
  std::vector<unsigned> t;
  t.push_back(1);
  vv.push_back(std::move(t));
  std::vector<std::vector<std::string>> ss;
  std::vector<std::string> u;
  u.push_back("x");
  ss.push_back(u);
  return (int)(vv.size() + ss.size());
}
int main() { return f() > 100; }
