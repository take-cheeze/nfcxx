// EXIT: 0
// waitpid writes the status only on success, so the status must already be initialized (a write argument).
#include <sys/wait.h>
int main() {
  int st = 0;
  int r = waitpid(1, &st, WNOHANG);
  return r < 0 ? 1 : st;
}
