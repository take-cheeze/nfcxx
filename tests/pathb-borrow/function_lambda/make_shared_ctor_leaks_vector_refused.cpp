// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same into a global vector.
#include <memory>
#include <vector>
std::vector<const int*> reg;
struct T { int v; T(const int &a) : v(a) { reg.push_back(&a); } };
static void f() { int x = 5; auto p = std::make_shared<T>(x); }
int main() { f(); return *reg[0]; }
