// EXIT: 0
// A whole file copied into an ostringstream through the stream's own filebuf: the pointer rdbuf returns borrows the
// ifstream, and the inserter copies from it.
#include <fstream>
#include <sstream>
#include <string>
static std::string slurp(const char *path) {
  std::ifstream in(path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}
int main() { return slurp("/nonexistent").empty() ? 0 : 1; }
