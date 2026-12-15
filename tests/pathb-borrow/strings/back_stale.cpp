// EXIT: 1
// DIAG: main: loan-conflict: s
// A reference to the last character used after a push_back, which may reallocate the buffer.
#include <string>
int main() {
  std::string s("hello");
  char &c = s.back();
  s.push_back('x');
  return c;
}
