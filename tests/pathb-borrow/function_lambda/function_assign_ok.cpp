// EXIT: 0
// Assignment from a lambda of plain captures, and a std::function parameter called after the lambda's source local ended.
#include <functional>
static int run(const std::function<int(int)> &f) { return f(2); }
int main() {
  std::function<int(int)> f;
  {
    int k = 10;
    f = [k](int a) { return a + k; };
  }
  return (f(1) == 11 && run(f) == 12) ? 0 : 1;
}
