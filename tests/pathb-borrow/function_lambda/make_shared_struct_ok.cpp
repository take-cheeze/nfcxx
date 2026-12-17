// EXIT: 0
// A struct of scalars keeps no address whatever its constructor does with the arguments.
#include <memory>
struct P { int a; double b; P(int a_, double b_) : a(a_), b(b_) {} };
static int f() { int a = 1; auto p = std::make_shared<P>(a, 2.0); return p->a; }
int main() { return f() == 1 ? 0 : 1; }
