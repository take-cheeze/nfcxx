// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// allocator_traits::construct of a reference_wrapper<int> from an int lvalue keeps the argument's address: a scalar argument is
// described only when the type built is that scalar, so the call gets no contract.
#include <memory>
#include <functional>
static int f() {
  std::allocator<std::reference_wrapper<int>> a;
  std::reference_wrapper<int> *p = a.allocate(2);
  {
    int x = 7;
    std::allocator_traits<std::allocator<std::reference_wrapper<int>>>::construct(a, p, x);
  }
  return 0;
}
int main() { return f(); }
