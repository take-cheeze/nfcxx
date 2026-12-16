// EXIT: 1
// DIAG: loan-conflict
// Reading the stream directly while an istreambuf_iterator over it is still used: the iterator holds the stream exclusively.
#include <fstream>
#include <iterator>
static int f(const char *path) {
  std::ifstream in(path);
  std::istreambuf_iterator<char> it(in);
  int c = in.get();
  return c + *it;
}
int main() { return f("/nonexistent") > 100 ? 1 : 0; }
