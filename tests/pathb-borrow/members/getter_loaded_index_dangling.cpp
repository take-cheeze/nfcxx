// The pointer such a getter returns is still the member's: when the array it points into has gone out of scope, a use of
// the result is reported.
// EXIT: 1
// DIAG: use-after-scope: buf
// ALL: 1
struct Obj {
  const char *strtab = nullptr;
  unsigned long strsz = 0;
  const char *str(unsigned long off) const { return strtab && off < strsz ? strtab + off : ""; }
};
int main() {
  const char *p;
  {
    char buf[8] = "abcdefg";
    Obj o;
    o.strtab = buf;
    o.strsz = 8;
    p = o.str(2);
  }
  return *p == 'c' ? 0 : 1;
}
