// EXIT: 3
// DIAG: refused: local access is outside its storage range
#include <limits.h>
#include <stdlib.h>
int main() {
  char buf[16] = {};
  return realpath(".", buf) != nullptr;
}
