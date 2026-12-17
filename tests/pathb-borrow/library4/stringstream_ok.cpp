// EXIT: 0
// std::stringstream: built, written through its ostream base, read back with str(), reset with str(s) and destroyed. Its constructor
// and destructor (and the basic_ios, ios_base, locale and streambuf parts they run) have contracts, as ostringstream's.
#include <sstream>
#include <string>
static int f(const std::string &seed) {
  std::stringstream ss;
  ss << "x" << 3;
  ss.str(seed);
  std::string out = ss.str();
  std::stringstream seeded(seed);
  return (int)(out.size() + seeded.str().size());
}
int main() { return f("abc") > 100 ? 1 : 0; }
