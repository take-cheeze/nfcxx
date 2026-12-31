// EXIT: 1
// DIAG: use-after-scope: b
// The read does not hide the bitset's lifetime: a bitset that ended is still reported.
#include <bitset>
bool has(const std::bitset<256> &b, unsigned c) { return b[c]; }
int main() {
  const std::bitset<256> *p;
  { std::bitset<256> b; p = &b; }
  return has(*p, 3) ? 1 : 0;
}
