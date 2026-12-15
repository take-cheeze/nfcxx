// memcpy into a local buffer initializes its bytes (a constant count), snprintf writes into a zeroed buffer, and
// fprintf writes a scalar to stderr, a FILE* loaded from a global (external memory). The gate checks each call
// (scripts/pathb-string.effects, scripts/pathb-stdio.effects).
#include <cstdio>
#include <cstring>
int main() {
  int src[4] = {1, 2, 3, 4};
  int dst[4];
  memcpy(dst, src, sizeof dst);
  char buf[32] = {};
  snprintf(buf, sizeof buf, "%d", dst[3]);
  fprintf(stderr, "copied %d\n", dst[3]);
  return dst[3] == 4 && strcmp(buf, "4") == 0 ? 0 : 1;
}
