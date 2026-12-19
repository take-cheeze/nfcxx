// EXIT: 1
// DIAG: use-after-scope
// The references that std::minmax returns point into its arguments: y ended before the address taken from the pair's member is read.
#include <algorithm>
int main() {
  int x = 3;
  const int *keep;
  {
    int y = 9;
    auto p = std::minmax(x, y);
    keep = &p.second;
  }
  return *keep;
}
