// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The remainder is stored only when the sleep is interrupted, which no contract form states: a local one is refused.
#include <time.h>
int main() {
  struct timespec req, rem;
  req.tv_sec = 0;
  req.tv_nsec = 1000;
  rem.tv_sec = 0;
  rem.tv_nsec = 0;
  nanosleep(&req, &rem);
  return (int)rem.tv_sec;
}
