// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A user type's constructor could store the address of a forwarded argument in a global: make_shared of it with arguments is refused.
#include <memory>
struct P { int a; double b; P(int a_, double b_) : a(a_), b(b_) {} };
static int f() { int a = 1; auto p = std::make_shared<P>(a, 2.0); return p->a; }
int main() { return f() == 1 ? 0 : 1; }
