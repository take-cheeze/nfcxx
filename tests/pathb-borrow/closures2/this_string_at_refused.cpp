// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::string::at throws out_of_range: throwing members are not allowed beside a closure over this.
#include <string>
struct A { int v = 7; int go(const std::string& s); };
int A::go(const std::string& s) {
  auto f = [this]() { return v; };
  char c = s.at(2);
  return f() + c;
}
