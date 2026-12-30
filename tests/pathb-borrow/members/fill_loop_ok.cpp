// A counted loop that stores one element in each round fills the array: `for (int i = 0; i < N; i++) b[i] = ...` leaves `b`
// initialized where the loop's own test ends it (tools/nix/remote.cpp Wire::put). A store at a dynamic index is a weak update,
// so before this rule the array stayed as it was.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
#include <cstddef>
static unsigned long take(const char *p, unsigned long n) { unsigned long s = 0; for (unsigned long i = 0; i < n; i++) s += (unsigned char)p[i]; return s; }
unsigned long put(unsigned long v) {
  char b[8];
  for (int i = 0; i < 8; i++) b[i] = (char)(v >> 8 * i);
  return (unsigned char)b[0] + (unsigned long)(unsigned char)b[7];
}
int squares() {
  int a[4];
  for (std::size_t i = 0; i < sizeof a / sizeof a[0]; ++i) {
    int v = (int)i;
    if (v > 100) return -1;
    a[i] = v * v;
    if (v == 2) continue;
  }
  return a[0] + a[1] + a[2] + a[3];
}
int first_two() {
  int a[4];
  for (int i = 0; i < 2; i++) a[i] = i + 1;
  return a[0] + a[1];
}
int main() { return (int)put(1) + squares() + first_two() == 18 ? 0 : 1; }
