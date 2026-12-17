// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same through a reference variable.
#include <memory>
int *g;
struct T { int v; T(int &a) : v(a) { g = &a; } };
static int run() { int x = 5; int &r = x; auto p = std::make_shared<T>(r); return p->v; }
int main() { run(); return *g; }
