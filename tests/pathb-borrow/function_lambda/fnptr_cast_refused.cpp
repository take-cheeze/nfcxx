// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A data address laundered into a function pointer by a cast and captured: a function pointer field is not plain.
#include <functional>
static std::function<int()> make() { int x = 5; int (*f)() = reinterpret_cast<int(*)()>(&x); return [f]() { return *reinterpret_cast<int*>(f); }; }
int main() { return make()(); }
