// EXIT: 3
// DIAG: a std::function that holds references of this frame is copied where the checker cannot follow it
// A copy into heap memory.
#include <functional>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  std::function<int()> *p = new std::function<int()>(f);
  int r = (*p)();
  delete p;
  return r;
}
