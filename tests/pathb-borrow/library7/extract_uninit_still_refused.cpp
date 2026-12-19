// EXIT: 1
// DIAG: uninitialized
// The regex_traits contract does not relax extraction: `is >> v` of an uninitialized local still needs it initialized (an extraction may leave it unchanged).
#include <sstream>
static int f() {
  long v;
  std::istringstream is("1f");
  is >> std::hex >> v;
  return (int)v;
}
int main() { return f(); }
