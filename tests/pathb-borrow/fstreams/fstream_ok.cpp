// EXIT: 0
// A bidirectional fstream: its istream base is at offset 0 and its ostream base after it, both borrowed from the
// opaque object. istringstream built from a string, extracted from and reset.
#include <fstream>
#include <sstream>
#include <string>
static int both(const std::string &p) {
  std::fstream f(p, std::ios::in | std::ios::out);
  char b[8] = {0};
  f.read(b, 8);
  f.clear();
  f.seekp(0);
  f.write(b, 8);
  f.flush();
  std::string l;
  std::getline(f, l);
  f.close();
  f.open(p.c_str(), std::ios::in);
  return f.is_open() && f.good() && !f.eof() ? (int)f.gcount() : 0;
}
static int words(const std::string &t) {
  std::istringstream is(t);
  std::string a;
  int b = 0;
  is >> a >> b;
  is.str("x 1");
  return is.fail() ? -1 : b;
}
int main() { return both("/nonexistent") + words("a 1") > 100 ? 1 : 0; }
