// The gathers that host_image.rb writes for reads of bytes at computed places (image_take): the values, and no read
// outside the pages of the bytes. The planes begin and end at pages that may not be read, at every alignment. Also the
// reads without gathers (image_pick).
#include "take.h"
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef IMAGE_TAKE
#error the gathers are not there
#endif
int main(void) {
  long pg = sysconf(_SC_PAGESIZE);
  uint8_t *m = mmap(0, 4 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED || mprotect(m, pg, PROT_NONE) || mprotect(m + 3 * pg, pg, PROT_NONE)) return 2;
  uint8_t *lo = m + pg;
  for (int i = 0; i < 2 * pg; i++) lo[i] = (uint8_t)(i * 7 + i / 251);
  static int32_t o[256];
  static uint8_t u[256 + 32];
  int bad = 0;
  for (int cut = 0; cut < 8; cut++)        // 0..3 bytes off the beginning, or off the end
    for (int r = 0; r < 600; r++) {
      const uint8_t *a = lo + (cut < 4 ? cut : 0);
      const int size = (int)(2 * pg) - (cut < 4 ? cut : cut - 4);
      const int n = r < 4 ? 256 : r % 257; // tails too
      for (int k = 0; k < n; k++) o[k] = r == 0 ? k : r == 1 ? size - 1 - k : r == 2 ? (k & 1) * (size - 1) : (r * 31 + k * 977) % size;
      const uint8_t *from = a;
      if (r == 3) {                        // offsets below the pointer
        from = a + size - 1;
        for (int k = 0; k < n; k++) o[k] = -k;
      }
      for (int k = 0; k < 288; k++) u[k] = 0xa5;
      image_take(u, from, o, n);
      for (int k = 0; k < n; k++) bad += u[k] != from[o[k]];
      for (int k = n; k < 288; k++) bad += u[k] != 0xa5; // nothing is written past the n
      for (int k = 0; k < 288; k++) u[k] = 0xa5;
      image_pick(u, from, o, n);
      for (int k = 0; k < n; k++) bad += u[k] != from[o[k]];
      for (int k = n; k < 288; k++) bad += u[k] != 0xa5;
    }
  printf("%s\n", bad ? "wrong" : "ok");
  return bad != 0;
}
