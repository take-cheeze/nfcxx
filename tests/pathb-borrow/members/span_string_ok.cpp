// A std::string's characters are memory it owns: the loan of the string is checked at the call, and the bytes are not tracked.
// EXIT: 0
// DIAG: (args (span char) (value unsigned_long))
// ALL: 3
#include <cstddef>
#include <cstdint>
#include <string>
std::uint32_t hash_bytes(const char *s, std::size_t n) {
  std::uint32_t h = 2166136261u;
  for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 16777619u;
  return h;
}
std::uint64_t sum(const std::uint32_t *a, std::size_t n) {
  std::uint64_t t = 0;
  for (std::size_t i = 0; i < n; ++i) t += a[i];
  return t;
}
int main() {
  const std::string str = "hello";
  std::uint32_t arr[3] = {1, 2, 3};
  return (hash_bytes(str.data(), str.size()) != 0 && sum(arr, 3) == 6) ? 0 : 1;
}
