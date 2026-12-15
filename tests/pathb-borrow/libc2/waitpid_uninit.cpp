// EXIT: 1
// DIAG: main: uninitialized: st
#include <sys/wait.h>
int main() {
  int st;
  int r = waitpid(1, &st, 0);
  return r < 0 ? 1 : st;
}
