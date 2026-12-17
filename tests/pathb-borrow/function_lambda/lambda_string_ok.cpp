// EXIT: 0
// A std::string captured by value is owned by the closure (its copy owns its characters): the function can outlive the local.
#include <functional>
#include <string>
static std::function<int()> make() {
  std::string s = "abc";
  return [s]() { return (int)s.size(); };
}
int main() { return make()() == 3 ? 0 : 1; }
