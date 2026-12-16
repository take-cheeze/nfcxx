// EXIT: 0
// An ifstream built from a path (a C string, then a std::string), read as a counted write into a zeroed buffer, line by
// line into a string, by extraction into initialized numbers, positioned with seekg/tellg, tested with the state
// queries (the virtual base std::basic_ios) and closed, through the contracts of scripts/pathb-stdio.effects.
#include <fstream>
#include <string>
static int first_bytes(const char *path) {
  std::ifstream in(path, std::ios::in | std::ios::binary);
  if (!in.is_open()) return -1;
  char buf[16] = {0};
  in.read(buf, 16);
  int got = (int)in.gcount();
  if (in.fail() || in.bad()) return -2;
  return got + (buf[0] == 'x');
}
static int lines(const std::string &path, std::string &out) {
  std::ifstream in(path);
  if (!in) return -1;
  std::string line;
  int n = 0;
  while (std::getline(in, line)) {
    out += line;
    n++;
  }
  in.clear();
  in.seekg(0, std::ios::end);
  long size = (long)in.tellg();
  in.seekg(0, std::ios::beg);
  int a = 0;
  double d = 0;
  in >> a >> d;
  if (in.eof()) n++;
  in.close();
  return n + (int)size + a + (int)d;
}
int main() {
  std::string s;
  return first_bytes("/nonexistent") + lines("/nonexistent", s) < 0 ? 0 : 1;
}
