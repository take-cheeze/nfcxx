// EXIT: 1
// DIAG: use-after-scope
// The contract of the std::function constructor does not check the callable, so the lambda's own body, which only the
// constructor reaches, is checked as the program's code: a use of a local after its scope is an error in it.
#include <functional>
static std::function<int()> make() {
  int x = 5;
  return [x]() {
    int *p = nullptr;
    {
      int y = x;
      p = &y;
    }
    return *p;
  };
}
int main() { return make()(); }
