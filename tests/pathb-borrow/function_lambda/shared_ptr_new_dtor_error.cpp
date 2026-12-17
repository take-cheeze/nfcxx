// EXIT: 1
// DIAG: return-local-address
// shared_ptr<T>(new T): the control block disposes the object, running a destructor only that contract reaches; it is checked.
#include <memory>
static int *bad() { int x = 1; return &x; }
struct T { int v; T(int a) : v(a) {} ~T() { v = *bad(); } };
int main() { std::shared_ptr<T> p(new T(3)); return 0; }
