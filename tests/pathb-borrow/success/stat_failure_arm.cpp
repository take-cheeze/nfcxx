// EXIT: 1
// DIAG: uninitialized: st
// The arm where stat failed reads the struct it did not fill.
#include <sys/stat.h>
int main(int argc, char **argv) {
  struct stat st;
  if (stat(argv[0], &st) == 0) return 0;
  return (int)st.st_size;
}
