// EXIT: 0
// A user type built with no arguments and a sound destructor.
#include <memory>
struct T { int v = 3; ~T() { v = 0; } };
static int f() { auto p = std::make_shared<T>(); return p->v; }
int main() { return f() == 3 ? 0 : 1; }
