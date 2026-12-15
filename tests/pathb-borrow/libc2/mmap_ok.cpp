// EXIT: 0
// mmap's result is memory no local reaches, which munmap takes back.
#include <sys/mman.h>
int main() {
  void *m = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) return 1;
  static_cast<char *>(m)[0] = 1;
  return munmap(m, 4096);
}
