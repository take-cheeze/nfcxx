// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The index out-parameter of std::stoi is external memory only: a local's address is not described (it may be null).
#include <string>
int main() {
  std::string s("12 ");
  unsigned long pos = 0;
  return std::stoi(s, &pos) == 12 ? (int)pos : 0;
}
