// The callee may read the whole rest of the buffer, so a local buffer with an uninitialized tail is refused at the call
// (not reported: the callee may stop early), as for a string argument.
// EXIT: 3
// DIAG: string or counted argument may read bytes not known to be initialized
// ALL: 3
#include <cstddef>
#include <cstdint>
std::uint32_t hash_bytes(const char *s, std::size_t n) {
  std::uint32_t h = 2166136261u;
  for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 16777619u;
  return h;
}
int main() {
  char buf[8];
  buf[0] = 'a';
  return hash_bytes(buf, 1) != 0 ? 0 : 1;
}
