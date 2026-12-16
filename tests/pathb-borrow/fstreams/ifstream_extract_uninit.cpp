// EXIT: 1
// DIAG: uninitialized: n
// An extraction stores its number only when the stream is good, which no contract form states exactly: the number must be
// initialized already (int n = 0), as waitpid's status must.
#include <fstream>
int main() {
  std::ifstream in("/nonexistent");
  int n;
  in >> n;
  return n;
}
