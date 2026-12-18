// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function that holds this returned from the member function: it would outlive the object (a local of the caller).
#include <functional>
struct C {
  int v = 1;
  std::function<int()> get() { return [this]() { return v; }; }
};
static std::function<int()> make() { C c; return c.get(); }
int main() { return make()(); }
