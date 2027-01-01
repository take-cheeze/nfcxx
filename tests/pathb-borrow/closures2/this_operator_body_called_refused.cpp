// EXIT: 3
// DIAG: refused: a function that holds a closure over this (or a std::function) calls something that may free or destroy an object
// The call operator of a closure over this is not a frame that makes the closure: its closure is its own argument, a local of the
// member function that made it. So its body is checked as a member function's is, also where it calls what may free (push_back
// reallocates through operator new and delete, which the program may replace), and it has a summary. The frame that makes the
// closure is the guarded one: it calls the closure, whose call operator may free, and is refused as before.
#include <vector>
struct A {
  std::vector<int> v;
  int n = 0;
  int run();
};
int A::run() {
  auto f = [this](int x) {
    v.push_back(x);
    return n + x;
  };
  return f(1);
}
