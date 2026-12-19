// EXIT: 0
// A std::vector of ints captured by value: the closure owns the elements.
#include <functional>
#include <vector>
static std::function<int()> make() {
  std::vector<int> v(3, 1);
  return [v]() { return (int)v.size(); };
}
int main() { return make()() == 3 ? 0 : 1; }
