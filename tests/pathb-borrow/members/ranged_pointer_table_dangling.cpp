// The same table where one element points to a local that has gone out of scope: the loaded pointer may be that one,
// so the call is an error, not accepted because the other elements are literals.
// EXIT: 1
// DIAG: use-after-scope: c
// ALL: 1
#include <cstring>
int pick(int i) {
  const char *table[2];
  {
    char c[4] = "abc";
    table[0] = c;
  }
  table[1] = "lit";
  return static_cast<int>(std::strlen(table[i & 1]));
}
int main() { return pick(1) == 3 ? 0 : 1; }
