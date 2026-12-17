// EXIT: 0
// A std::string built from a string literal, from a local string and from a default constructor owns its characters.
#include <memory>
#include <string>
static int f() {
  std::string s = "abc";
  auto p = std::make_shared<std::string>("hi");
  auto q = std::make_shared<std::string>(s);
  auto r = std::make_shared<std::string>();
  return (int)(p->size() + q->size() + r->size());
}
int main() { return f() == 5 ? 0 : 1; }
