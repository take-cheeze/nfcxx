// EXIT: 0
// DIAG: ok: local lifetime checks passed
// `stat(a, &x) == 0 && stat(b, &y) == 0 && ...`: the second call runs in an arm of the first test, and its own test is
// the value the && register is set to there. Where that register is nonzero both calls succeeded
// (tools/nix/store.cpp sameFile).
#include <sys/stat.h>
static bool same_file(const char *a, const char *b) {
  struct stat x, y;
  return stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
int main(int argc, char **argv) { return same_file(argv[0], argv[0]) ? 0 : 1; }
