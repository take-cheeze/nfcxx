// The method may read any element from the member's pointer on, and one of them is not initialized: the call is refused (the
// method may stop before it, so it is not reported as a read).
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  unsigned char buf[4];
  buf[0] = 1;
  Reader r{buf, 4, 0};
  return r.byte();
}
