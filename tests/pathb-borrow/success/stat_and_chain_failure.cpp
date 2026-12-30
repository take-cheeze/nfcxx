// EXIT: 1
// DIAG: uninitialized: y
// Where the chain is false either call may have failed, or the second may not have run.
#include <sys/stat.h>
static long ino(const char *a, const char *b) {
  struct stat x, y;
  if (!(stat(a, &x) == 0 && stat(b, &y) == 0)) return (long)y.st_ino;
  return 0;
}
int main(int argc, char **argv) { return ino(argv[0], argv[0]) != 0; }
