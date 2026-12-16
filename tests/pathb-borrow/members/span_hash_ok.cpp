// A loop over a pointer and a length (`s[i]` for i < n, or `*s++` up to a terminator) reads some prefix of the rest of the
// object the pointer names. Its argument is (span T): the callee may read any element from the pointer to the end of the
// object, which its caller checks as a whole (the string rule, without a terminator). A local buffer passed to it must be
// initialized to its end.
// EXIT: 0
// DIAG: (call-effects "_Z10hash_bytesPKcm" (returns unsigned_int) (nothrow) (noescape) (closed) (args (span char) (value unsigned_long)))
// ALL: 0
#include <cstddef>
#include <cstdint>
std::uint32_t hash_bytes(const char *s, std::size_t n) {
  std::uint32_t h = 2166136261u;
  for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 16777619u;
  return h;
}
std::uint32_t elf_hash(const char *s) {
  std::uint32_t h = 0, g;
  while (*s) {
    h = (h << 4) + (unsigned char)*s++;
    if ((g = h & 0xf0000000)) h ^= g >> 24;
    h &= ~g;
  }
  return h;
}
std::uint64_t sum(const std::uint32_t *a, std::size_t n) {
  std::uint64_t t = 0;
  for (std::size_t i = 0; i < n; ++i) t += a[i];
  return t;
}
int main() {
  char buf[4] = {'a', 'b', 'c', 'd'};
  std::uint32_t arr[3] = {1, 2, 3};
  return (hash_bytes(buf, 4) != 0 && elf_hash("abc") != 0 && sum(arr, 3) == 6) ? 0 : 1;
}
