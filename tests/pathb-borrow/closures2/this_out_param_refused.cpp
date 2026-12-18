// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this written to an out parameter, and used after the object ended.
#include <functional>
struct C {
  int v = 1;
  int run(std::function<int()>& out) { out = [this]() { return v; }; return 0; }
};
int main() {
  std::function<int()> f;
  {
    C c;
    c.run(f);
  }
  return f();
}
