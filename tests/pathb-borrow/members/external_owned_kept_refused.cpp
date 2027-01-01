// A callee that may keep the pointer though it stores it in no field of its own: it gives it to a std::unique_ptr, whose
// constructor keeps what it is given. No `(passed K ...)` is inferred, and memory that a vector owns is refused.
// EXIT: 3
// DIAG: refused: external-only call argument that the callee may keep names memory a place owns
// ALL: 3
#include <memory>
#include <vector>
struct G { int x; };
std::unique_ptr<G> owner;
void own(G *g) {
  std::unique_ptr<G> u(g);
  owner = std::move(u);
}
int main() {
  std::vector<G> v(2);
  own(v.data());
  return 0;
}
