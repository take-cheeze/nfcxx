// The same with every element initialized: the helper's parameter is (span unsigned_char), which the caller's array satisfies.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
unsigned char first(const unsigned char *d, unsigned long n) {
  Reader r{d, n, 0};
  return r.byte();
}
int main() {
  unsigned char buf[4] = {1, 2, 3, 4};
  return first(buf, 4) == 1 ? 0 : 1;
}
