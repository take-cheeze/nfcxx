// A getter of a pointer member, moved by a dynamic offset (`strtab + off`), returns the pointer the member holds, moved
// within its object: (loaded 0 0). The not-found paths return a string literal and a null pointer, which alias nothing.
// EXIT: 0
// DIAG: (call-effects "_ZNK3Obj3strEm" (returns (ptr (const char)) (loaded 0 0))
// ALL: 0
struct Obj {
  const char *strtab = nullptr;
  unsigned long strsz = 0;
  const char *str(unsigned long off) const { return strtab && off < strsz ? strtab + off : ""; }
  const char *find(unsigned long off) const {
    if (off < strsz) return strtab + off;
    return nullptr;
  }
};
int main() {
  static const char tab[8] = "abcdefg";
  Obj o;
  o.strtab = tab;
  o.strsz = 8;
  return o.str(2)[0] == 'c' && o.find(9) == nullptr ? 0 : 1;
}
