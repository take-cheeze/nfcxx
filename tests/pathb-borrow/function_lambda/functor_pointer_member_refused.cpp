// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A functor object with a pointer member keeps it.
#include <functional>
struct Get { const int *p; int operator()() const { return *p; } };
static std::function<int()> make() { int x = 5; Get g{&x}; return g; }
int main() { return make()(); }
