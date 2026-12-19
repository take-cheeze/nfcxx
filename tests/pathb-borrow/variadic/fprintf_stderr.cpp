// EXIT: 0
// DIAG: ok: local lifetime checks passed
// fprintf to stderr, a FILE* loaded from a global (external memory), and snprintf into a zeroed local buffer, whose
// bytes stay initialized under snprintf's weak update.
#include <stdio.h>
int main() {
  char buf[16] = {};
  snprintf(buf, sizeof buf, "%d", 42);
  fprintf(stderr, "%s %d\n", "n", (int)buf[0]);
  return 0;
}
