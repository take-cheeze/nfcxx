// EXIT: 3
// DIAG: a std::function that holds references of this frame is copied where the checker cannot follow it
// A loan-carrying function thrown: the exception object outlives the frame.
#include <functional>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  throw f;
}
