// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A user type with a buggy destructor and a constructor argument is refused (see make_shared_dtor_error.cpp for the checked destructor).
#include <memory>
struct T { int v; T(int a) : v(a) {} ~T() { int *p; { int y = v; p = &y; } v = *p; } };
int main() { auto p = std::make_shared<T>(3); return 0; }
