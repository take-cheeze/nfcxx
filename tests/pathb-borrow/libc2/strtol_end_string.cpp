// EXIT: 1
// DIAG: main: loan-conflict: s
// The end pointer borrows the string's buffer: appending to the string invalidates it.
#include <stdlib.h>
#include <string>
int main() {
  std::string s = "12x";
  char *end;
  unsigned long v = strtoul(s.c_str(), &end, 10);
  s += "y";
  return *end + static_cast<int>(v);
}
