// A write through the indexed member: the summary's span is read only, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Writer {
  unsigned char *p;
  unsigned long n, pos;
  void put(unsigned char v) { if (pos < n) p[pos++] = v; }
};
int main() {
  unsigned char buf[4] = {1, 2, 3, 4};
  Writer w{buf, 4, 0};
  w.put(9);
  return buf[0] == 9 ? 0 : 1;
}
