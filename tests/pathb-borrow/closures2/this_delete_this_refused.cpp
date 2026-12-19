// EXIT: 3
// DIAG: refused:
// delete this while a std::function over this is live in the member function.
#include <functional>
struct A {
  int v = 7;
  int die() {
    std::function<int()> f = [this] { return v; };
    delete this;
    return f();
  }
};
int main() { return (new A)->die(); }
