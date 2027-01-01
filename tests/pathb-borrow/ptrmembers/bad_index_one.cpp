// The reader is made over one object that a reference parameter names. What follows that object is the caller's to check, so
// the parameter becomes (span unsigned_char), and the caller's array with an element that is not initialized is refused.
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
unsigned char one(const unsigned char &c) {
  Reader r{&c, 4, 0};
  return r.byte();
}
int main() {
  unsigned char buf[4];
  buf[0] = 1;
  return one(buf[0]);
}
