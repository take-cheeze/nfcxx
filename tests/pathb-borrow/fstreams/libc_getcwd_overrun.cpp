// EXIT: 3
// DIAG: refused: local access is outside its storage range
// getcwd's size is past the buffer: refused, as fgets's is.
#include <unistd.h>
int main() {
  char cwd[16] = {0};
  return getcwd(cwd, 64) ? 0 : 1;
}
