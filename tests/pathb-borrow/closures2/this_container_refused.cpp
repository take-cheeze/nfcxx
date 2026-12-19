// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this pushed into a container the caller owns.
#include <functional>
#include <vector>
struct C {
  int v = 1;
  void arm(std::vector<std::function<int()>>& out) { out.push_back([this]() { return v; }); }
};
int main() {
  C c;
  std::vector<std::function<int()>> o;
  c.arm(o);
  return o[0]();
}
