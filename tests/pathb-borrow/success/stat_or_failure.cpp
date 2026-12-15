// EXIT: 1
// DIAG: uninitialized: st
// The right operand of `stat(...) == 0 || ...` runs where stat failed: its read of the struct is reported.
#include <sys/stat.h>
int main(int argc, char **argv) {
  struct stat st;
  if (::stat(argv[0], &st) == 0 || st.st_mode == 0) return 1;
  return 0;
}
