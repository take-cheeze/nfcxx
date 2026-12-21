#include <cstddef>
#include <cstring>

void copy_disjoint(char* buf) {
  std::memcpy(buf + 4, buf, 4);
}

void copy_overlap(char* buf) {
  std::memcpy(buf + 2, buf, 4);
}

void copy_distinct_locals() {
  char a[8];
  char b[8];
  std::memcpy(a, b, 8);
}
