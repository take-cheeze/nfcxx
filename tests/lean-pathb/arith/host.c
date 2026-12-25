/* Puts the requests of a file (one a line, `/` for a line end) to the library entry, on the caller's stack and on a
 * thread of its own, and prints the answers. `refused` stands for a call that failed: without GMP a number that does not
 * fit 64 bits ends it. */
#include <stdio.h>
#include <string.h>
#include "leanrt.h"

int main(int argc, char **argv) {
  static char line[1 << 16];
  FILE *f = argc > 1 ? fopen(argv[1], "r") : NULL;
  if (!f) return 2;
  while (fgets(line, sizeof line, f)) {
    size_t n = strcspn(line, "\n"), a = 0, b = 0;
    char *x, *y;
    for (size_t i = 0; i < n; ++i) if (line[i] == '/') line[i] = '\n';
    x = leanrt_call_string_here(line, n, &a);
    if (!x && !leanrt_last_panic()[0]) { puts("no reason given"); return 1; }
    y = leanrt_call_string(line, n, &b);
    if (!x != !y || (x && (a != b || memcmp(x, y, a) != 0))) { puts("the two calls differ"); return 1; }
    puts(x ? x : "refused");
    leanrt_free_string(x);
    leanrt_free_string(y);
  }
  return 0;
}
