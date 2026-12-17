// EXIT: 0
// A std::unique_ptr with the default deleter holds only the pointer to its heap object, which no contract lets a local address into, so a
// move of one into a vector or a map holds none either.
#include <map>
#include <memory>
#include <string>
#include <vector>
struct Node { int v; };
static int f() {
  std::vector<std::unique_ptr<Node>> v;
  v.emplace_back(new Node{2});
  v.push_back(std::unique_ptr<Node>(new Node{3}));
  auto p = std::make_unique<Node>(Node{4});
  v.push_back(std::move(p));
  std::map<std::string, std::unique_ptr<Node>> m;
  m["a"] = std::unique_ptr<Node>(new Node{1});
  m.emplace(std::string("b"), std::make_unique<Node>(Node{2}));
  return v[0]->v + (int)v.size() + m["a"]->v;
}
int main() { return f(); }
