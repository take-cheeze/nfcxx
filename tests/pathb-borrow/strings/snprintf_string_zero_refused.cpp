// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// snprintf with a count of zero writes nothing, not even a terminator.
#include <cstdio>
#include <cstring>
int main(int argc, char **) {
  char b[32];
  std::snprintf(b, 0, "%d", argc);
  return (int)std::strlen(b);
}
