// EXIT: 3
// DIAG: a std::function is written by a closure that is called through a std::function
// A function reassigned from inside its own closure: the running closure would be destroyed (heap-use-after-free).
#include <functional>
int main() {
  int a = 1, b = 2, c = 3;
  std::function<int()> f;
  f = [&] { f = [] { return 0; }; return a + b + c; };
  return f() - 6;
}
