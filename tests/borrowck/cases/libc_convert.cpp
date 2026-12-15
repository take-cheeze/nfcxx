// Contracts of scripts/pathb-libc.effects: strtoul's end pointer borrows the string, mmap's memory is external,
// fgets and realpath write a zeroed buffer, and waitpid writes an initialized status.
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>

int main() {
  char digits[8] = {'4', '2', 'x', 0};
  char *end = nullptr;
  unsigned long v = strtoul(digits, &end, 10);
  if (v != 42 || *end != 'x') return 1;
  if (strtoul(digits, nullptr, 10) != 42) return 2;
  void *m = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) return 3;
  static_cast<char *>(m)[0] = 1;
  if (munmap(m, 4096) != 0) return 4;
  char path[PATH_MAX] = {};
  if (!realpath("/", path) || path[0] != '/') return 5;
  char line[16] = {};
  FILE *f = fopen("/dev/null", "r");
  if (!f) return 6;
  if (fgets(line, sizeof line, f) != nullptr) return 7;
  fclose(f);
  int st = 0;
  if (waitpid(-1, &st, WNOHANG) > 0) return 8;  // this process has no children
  return 0;
}
