// EXIT: 1
// DIAG: use-after-scope
// The shared object's destructor runs from the control block's vtable, which only the make_shared contract reaches: it is checked as
// program code, so a use-after-scope in it is an error.
#include <memory>
struct T { int v = 0; ~T() { int *p; { int y = v; p = &y; } v = *p; } };
int main() { auto p = std::make_shared<T>(); return 0; }
