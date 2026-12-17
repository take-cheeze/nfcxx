// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same through void * and back.
#include <functional>
static std::function<int()> make() { int x = 5; void *v = &x; int (*f)() = (int(*)())v; return [f]() { void*w=(void*)f; return *(int*)w; }; }
int main() { return make()(); }
