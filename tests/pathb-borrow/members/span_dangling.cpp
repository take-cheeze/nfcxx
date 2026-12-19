// A span argument is read during the call only, but its pointer is an ordinary pointer: using it after the buffer's scope
// ended is reported.
// EXIT: 1
// DIAG: use-after-scope: buf
// ALL: 1
#include <cstddef>
#include <cstdint>
std::uint32_t hash_bytes(const char *s, std::size_t n) {
  std::uint32_t h = 2166136261u;
  for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 16777619u;
  return h;
}
int main() {
  const char *p;
  std::uint32_t h;
  {
    char buf[4] = {1, 2, 3, 4};
    p = buf;
    h = hash_bytes(p, 4);
  }
  return hash_bytes(p, 4) + h != 0 ? 0 : 1;
}
