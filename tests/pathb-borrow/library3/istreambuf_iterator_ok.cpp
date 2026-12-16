// EXIT: 0
// std::istreambuf_iterator<char> over a file stream: the range constructor of std::string, and a manual loop with the
// end iterator, operator*, operator++ and operator==.
#include <fstream>
#include <iterator>
#include <string>
static std::string slurp(const char *path) {
  std::ifstream in(path);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
static int count(const char *path) {
  std::ifstream in(path);
  std::istreambuf_iterator<char> it(in), end;
  int n = 0;
  while (it != end) {
    if (*it == '\n') ++n;
    ++it;
  }
  return n;
}
int main() { return slurp("/nonexistent").size() + count("/nonexistent") > 100 ? 1 : 0; }
