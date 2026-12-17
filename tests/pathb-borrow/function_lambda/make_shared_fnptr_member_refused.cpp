// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A plain-looking argument struct holding a laundered function pointer, built into a make_shared object.
#include <memory>
// arg is plain struct holding a fn-pointer laundered from &x
struct A { int (*f)(); };
struct T { A a; T(const A &x) : a(x) {} };
static std::shared_ptr<T> mk() { int x = 5; A a{reinterpret_cast<int(*)()>(&x)}; return std::make_shared<T>(a); }
int main() { auto p = mk(); return *reinterpret_cast<int*>(p->a.f); }
