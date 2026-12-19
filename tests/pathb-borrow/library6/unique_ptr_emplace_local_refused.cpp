// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// emplace_back(&local) would build a unique_ptr that deletes a local: the pointer the vector keeps must be external.
#include <memory>
#include <vector>
struct Node {
  int v;
};
static int f() {
  Node n{1};
  std::vector<std::unique_ptr<Node>> v;
  v.emplace_back(&n);
  return n.v;
}
int main() { return f(); }
