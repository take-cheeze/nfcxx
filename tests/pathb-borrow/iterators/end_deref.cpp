// EXIT: 3
// DIAG: refused: access through an address-only owned pointer (an end iterator)
// *(end() - 1): an access through the end iterator's address-only loan is refused (back() is the checked spelling).
#include <vector>
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  return *(xs.end() - 1);
}
