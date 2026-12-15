// EXIT: 1
// DIAG: main: uninitialized: buf
// A string compared before it is constructed.
#include <string>
int main() {
  alignas(std::string) char buf[sizeof(std::string)];
  std::string &s = *reinterpret_cast<std::string *>(buf);
  return s.compare(0, 1, "a");
}
