unsigned lcg(unsigned x, int n) {
  for (int i = 0; i < n; ++i) {
    x = x * 1664525u + 1013904223u;
    if (x & 0x100u) x ^= 0x5a5a5a5au;
  }
  return x;
}
int main() { return (int)(lcg(1u, 200) & 0xffu); }
