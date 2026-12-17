// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// [this] is a captured pointer to the object (here a local).
#include <functional>
struct C {
  int v = 1;
  std::function<int()> get() { return [this]() { return v; }; }
};
static std::function<int()> make() { C c; return c.get(); }
int main() { return make()(); }
