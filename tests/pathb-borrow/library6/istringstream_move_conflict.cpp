// EXIT: 1
// DIAG: loan-conflict
// The moved-from string is written: a pointer into its characters that is used afterwards conflicts.
#include <sstream>
#include <string>
static int f() {
  std::string s("12 34 and some longer text so the buffer is on the heap");
  const char *c = s.c_str();
  std::istringstream is(std::move(s));
  return *c;
}
int main() { return f(); }
