// EXIT: 1
// DIAG: main: loan-conflict: s
// A pointer into a string used after swap, which exchanges the buffers.
#include <string>
int main() {
  std::string s("hello"), u("bye");
  const char *p = s.c_str();
  s.swap(u);
  return *p;
}
