// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// A store into the buffer may replace the terminator: it is no longer known to be a string.
#include <cstdio>
#include <cstring>
int main(int argc, char **) {
  char b[32];
  std::snprintf(b, sizeof b, "%d", argc);
  b[argc & 3] = 'x';
  return (int)std::strlen(b);
}
