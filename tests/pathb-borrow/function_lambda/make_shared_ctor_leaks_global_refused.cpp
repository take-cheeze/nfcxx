// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// T's constructor stores the address of its forwarded argument in a global.
#include <memory>
const int *g;
struct T { int v; T(const int &a) : v(a) { g = &a; } };
static void f() { int x = 5; auto p = std::make_shared<T>(x); }
int main() { f(); return *g; }
