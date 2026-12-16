// A pointer converted to an integer to be hashed or ordered (`reinterpret_cast<uintptr_t>(v.o)`): an external field's
// pointer is external memory, which holds no local address, so the integer carries none. The function gets a summary.
// EXIT: 0
// DIAG: (call-effects "_Z8hash_ptrRK3Val" (returns unsigned_int)
// ALL: 0
#include <cstdint>
struct Obj { int x; };
struct Val {
  unsigned char t;
  [[nfcxx::external]] Obj *o;
};
std::uint32_t hash_ptr(const Val &v) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(v.o) >> 4); }
int main() {
  static Obj g;
  Val v{1, &g};
  return hash_ptr(v) != 0 ? 0 : 1;
}
