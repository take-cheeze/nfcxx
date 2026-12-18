// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// A loan-carrying function as a member of a local struct: the struct's destructor is a callee that may keep it.
#include <functional>
struct P {
  int a = 1;
  std::function<int()> cb;
};
int main() {
  int x = 1;
  P p;
  p.cb = [&] { return x; };
  return p.cb() + p.a;
}
