// A write to the object while a pointer to its trailing storage is live conflicts with the loan the call took.
// EXIT: 1
// DIAG: loan-conflict
// ALL: 1
#include <cstdint>
struct GC { unsigned char tag; };
struct Str : GC {
  std::uint32_t hash, len;
  const char *data() const { return reinterpret_cast<const char *>(this + 1); }
};
int main() {
  Str s{};
  const char *p = s.data();
  s.len = 4;
  return *p;
}
