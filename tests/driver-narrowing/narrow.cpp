#include <cstdio>
#include <string>
std::string s{-58, 300, 109};
char c[]{300};
int i{2.5};
unsigned u{-1};
float f{16777217};
int x = 511;
unsigned char v{x};
int main() { printf("%d %d %d %d %d %u %.1f %d\n", (unsigned char)s[0], (unsigned char)s[1], (int)s.size(), (int)c[0], i, u, f, v); }
