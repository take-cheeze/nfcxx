// EXIT: 0
// DIAG: ok: local lifetime checks passed
// After `stat(...) != 0 || ...` returns, the call succeeded: the condition's register is a nonzero constant where it
// failed, so where the register is zero the struct is filled (nfceval::build::ensure_cache_dir).
#include <sys/stat.h>
#include <unistd.h>
int owned_dir(const char *d) {
  struct stat st;
  if (::stat(d, &st) != 0 || !S_ISDIR(st.st_mode)) return 1;
  if (st.st_uid != ::getuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) return 2;
  return 0;
}
int main(int argc, char **argv) { return owned_dir(argv[0]) == 1; }
