// memcpy reads every byte of its count from the source: src[1..3] were never written, an uninitialized read.
#include <cstring>
int main() {
  int src[4];
  src[0] = 1;
  int dst[4];
  memcpy(dst, src, sizeof dst);
  return dst[0];
}
