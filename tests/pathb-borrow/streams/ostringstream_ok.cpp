// EXIT: 0
// An ostringstream built, written with <<, read back with str() and destroyed, through the contracts of
// scripts/pathb-streams.effects.
#include <sstream>
#include <string>
static std::string label(const std::string &name, int n) {
  std::ostringstream os;
  os << name << ':' << n << " items";
  return os.str();
}
int main() {
  std::string s = label("x", 3);
  return s.size() == 9 ? 0 : 1;
}
