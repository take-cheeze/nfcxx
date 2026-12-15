// EXIT: 0
// DIAG: ok: local lifetime checks passed
// stat fills the struct when it returns 0 ((success zero)): a read after an early return on failure is checked.
#include <sys/stat.h>
long size_of(const char *p) {
  struct stat st;
  if (stat(p, &st) != 0) return -1;
  return st.st_size;
}
int main(int argc, char **argv) { return size_of(argv[0]) > 0 ? 0 : 1; }
