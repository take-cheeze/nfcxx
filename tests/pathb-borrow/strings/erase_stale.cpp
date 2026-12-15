// EXIT: 1
// DIAG: main: loan-conflict: s
// A pointer into a string used after erase.
#include <string>
int main() {
  std::string s("hello");
  const char *p = s.data();
  s.erase(0, 1);
  return *p;
}
