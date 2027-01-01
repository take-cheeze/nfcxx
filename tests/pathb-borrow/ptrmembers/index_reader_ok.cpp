// A byte reader: `p[pos++]` moves the member's pointer by a field of the same object, which the method also writes.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  unsigned char buf[4] = {1, 2, 3, 4};
  Reader r{buf, 4, 0};
  return r.byte() == 1 && r.byte() == 2 ? 0 : 1;
}
