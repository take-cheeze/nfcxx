// The trailing storage lives as long as the object: a pointer to it used after the object's scope ended is reported.
// EXIT: 1
// DIAG: inactive-loan: &_ZNK3Str4dataEv#1
// ALL: 1
#include <cstdint>
struct GC { unsigned char tag; };
struct Str : GC {
  std::uint32_t hash, len;
  const char *data() const { return reinterpret_cast<const char *>(this + 1); }
};
int main() {
  const char *p;
  {
    Str s{};
    s.len = 0;
    p = s.data();
  }
  return *p;
}
