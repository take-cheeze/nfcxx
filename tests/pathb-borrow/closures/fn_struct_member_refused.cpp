// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// A struct with a std::function member that holds a reference, handed to a callee.
#include <functional>
struct S { std::function<int()> cb; };
S make() {
  int x = 1;
  S s;
  s.cb = [&x] { return x; };
  return s;
}
int main() { S s = make(); return s.cb(); }
