// EXIT: 1
// DIAG: uninitialized
// An inserter reads its value argument: an int never assigned is an uninitialized read at the call.
#include <sstream>
#include <string>
static std::string label(bool b) {
  std::ostringstream os;
  int n;
  if (b) n = 1;
  os << n;
  return os.str();
}
int main() { return label(true).size() == 1 ? 0 : 1; }
