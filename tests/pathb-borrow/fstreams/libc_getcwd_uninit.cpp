// EXIT: 1
// DIAG: main: uninitialized: cwd[0..1]
// getcwd's buffer is a weak update: reading it unzeroed is an error.
#include <unistd.h>
int main() {
  char cwd[32];
  getcwd(cwd, sizeof cwd);
  return cwd[0] == '/' ? 0 : 1;
}
