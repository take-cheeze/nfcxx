// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A struct with a pointer member could keep the address of a local passed to its constructor.
#include <memory>
struct H { int *p; H(int *p_) : p(p_) {} };
static std::shared_ptr<H> make() { int x = 5; return std::make_shared<H>(&x); }
int main() { return *make()->p; }
