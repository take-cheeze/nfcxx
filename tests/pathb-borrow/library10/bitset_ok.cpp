// EXIT: 0
// bitset::operator[] const reads one word of the set.
#include <bitset>
bool has(const std::bitset<256> &b, unsigned c) { return b[c]; }
int main() { std::bitset<256> b; return has(b, 3) ? 1 : 0; }
