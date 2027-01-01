// The array the indexed member points into has gone out of scope at the call.
// EXIT: 1
// DIAG: use-after-scope: buf
// ALL: 1
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  Reader r{nullptr, 0, 0};
  {
    unsigned char buf[4] = {1, 2, 3, 4};
    r = Reader{buf, 4, 0};
  }
  return r.byte();
}
