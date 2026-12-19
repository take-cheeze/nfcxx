// EXIT: 1
// DIAG: loan-conflict
// getline rewrites the string, so a c_str() pointer taken before it is stale after: the checker reports it as it does
// for any mutator of the string.
#include <fstream>
#include <string>
int main() {
  std::ifstream in("/nonexistent");
  std::string line("abc");
  const char *p = line.c_str();
  std::getline(in, line);
  return p[0] == 'a' ? 0 : 1;
}
