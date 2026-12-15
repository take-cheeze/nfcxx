// EXIT: 1
// DIAG: main: loan-conflict: s
// A pointer into a string used after insert, which may reallocate its buffer.
#include <string>
int main() {
  std::string s("hello");
  const char *p = s.c_str();
  s.insert(0, "abc");
  return *p;
}
