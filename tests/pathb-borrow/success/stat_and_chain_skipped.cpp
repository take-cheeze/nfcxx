// EXIT: 1
// DIAG: uninitialized: y
// The second call is skipped where b is null, and the && register is nonzero there too: y may not be filled.
#include <sys/stat.h>
static long ino(const char *a, const char *b) {
  struct stat x, y;
  if (stat(a, &x) == 0 && (b == nullptr || stat(b, &y) == 0)) return (long)y.st_ino;
  return 0;
}
int main(int argc, char **argv) { return ino(argv[0], argc > 1 ? argv[1] : nullptr) != 0; }
