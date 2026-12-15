// EXIT: 0
// DIAG: ok: local lifetime checks passed
// fread writes at most size * n bytes of a buffer, and fwrite reads exactly size * n ((counted T K M)).
#include <stdio.h>
int main() {
  int buf[4] = {};
  FILE *f = fopen("/dev/null", "rb");
  if (!f) return 1;
  unsigned long n = fread(buf, sizeof(int), 4, f);
  fwrite(buf, 2, 8, stdout);
  fclose(f);
  return (int)n + buf[3];
}
