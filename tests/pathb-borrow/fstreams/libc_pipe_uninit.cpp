// EXIT: 1
// DIAG: main: uninitialized: fds[0..4]
// pipe fills the descriptors only when it returns 0: reading them without the test is an error.
#include <unistd.h>
int main() {
  int fds[2];
  pipe(fds);
  return fds[0] > 0 ? 0 : 1;
}
