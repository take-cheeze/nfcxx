// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this put on the heap (make_shared).
#include <functional>
#include <memory>
struct C {
  int v = 1;
  std::shared_ptr<std::function<int()>> arm() { return std::make_shared<std::function<int()>>([this]() { return v; }); }
};
int main() {
  C c;
  auto p = c.arm();
  return (*p)();
}
