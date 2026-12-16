// A getter for the storage that follows its object, `reinterpret_cast<const char *>(this + 1)` (a GC string header
// followed by its characters in one allocation), returns memory the object owns: its summary is `(owned 0 shared)`, the
// pointer one past the argument's region matching the owned source. Callers get a pointer that keeps the object borrowed.
// EXIT: 0
// DIAG: (call-effects "_ZNK3Str4dataEv" (returns (ptr (const char)) (owned 0 shared))
// ALL: 3
#include <cstdint>
#include <cstdlib>
#include <cstring>
struct GC { unsigned char tag; };
struct Str : GC {
  std::uint32_t hash, len;
  const char *data() const { return reinterpret_cast<const char *>(this + 1); }
  char *mdata() { return reinterpret_cast<char *>(this + 1); }
};
bool same(const Str *a, const Str *b) { return a->len == b->len && std::memcmp(a->data(), b->data(), a->len) == 0; }
int main() {
  Str *s = static_cast<Str *>(std::malloc(sizeof(Str) + 8));
  s->tag = 0;
  s->hash = 0;
  s->len = 3;
  std::memcpy(s->mdata(), "abc", 3);
  int r = same(s, s) ? 0 : 1;
  std::free(s);
  return r;
}
