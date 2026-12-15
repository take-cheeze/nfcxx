// EXIT: 0
// DIAG: ok: local lifetime checks passed
// fread initializes the buffer only when it read every item ((success arg 2)): the bytes are read under the test of
// its result, directly or through && (a register set only where the call succeeded).
#include <stdio.h>
#include <string.h>
bool elf64(FILE *f) {
  unsigned char h[20];
  return fread(h, 1, sizeof h, f) == sizeof h && memcmp(h, "\177ELF", 4) == 0 && h[4] == 2 && (h[18] | h[19] << 8) == 62;
}
int first(FILE *f) {
  unsigned char h[4];
  if (fread(h, 1, 4, f) != 4) return -1;
  return h[0];
}
int main() { return elf64(stdin) + first(stdin) > 100; }
