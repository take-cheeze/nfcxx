// A range-for over a local `const` array (`for (x : parts)`, whose iterators are a pointer advanced in a loop) is a loop over
// a local array like any other: the array's type is `(const (array N T))`, which the dynamic-index view looked past.
// EXIT: 0
// DIAG: (call-effects "_Z9tier_sitemi" (returns unsigned_int)
// ALL: 0
#include <cstdint>
std::uint32_t tier_site(std::uint64_t serial, int p) {
  const std::uint64_t parts[2] = {serial, static_cast<std::uint64_t>(p)};
  std::uint32_t h = 2166136261u;
  for (std::uint64_t x : parts)
    for (int b = 0; b < 8; ++b) {
      h ^= static_cast<std::uint32_t>((x >> (8 * b)) & 0xff);
      h *= 16777619u;
    }
  return h;
}
int main() { return tier_site(1, 2) != 0 ? 0 : 1; }
