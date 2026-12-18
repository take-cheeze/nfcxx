// EXIT: 3
// DIAG: a std::function is written by a closure that is called through a std::function
// A closure that reassigns a different function is refused too: the checker does not follow which closure runs.
#include <functional>
int main() {
  int a = 1;
  std::function<int()> g = [] { return 0; };
  std::function<int()> f = [&] { g = [] { return 1; }; return a; };
  return f() + g();
}
