// EXIT: 1
// DIAG: uninitialized: s
// A flag read before the call says nothing of the call: the struct is read where the call of this round may have failed.
#include <sys/stat.h>
extern bool g;
bool g;
static long sum(const char *p, int n) {
  long t = 0;
  struct stat s;
  for (int k = 0; k < n; k++) {
    bool c = g;
    int r = stat(p, &s);
    if (c) t += (long)s.st_ino;
    if (r != 0) break;
  }
  return t;
}
int main(int argc, char **argv) { return sum(argv[0], argc) != 0; }
