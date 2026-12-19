// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
#include <sys/mman.h>
int main() {
  char buf[16] = {};
  return munmap(buf, sizeof buf);
}
