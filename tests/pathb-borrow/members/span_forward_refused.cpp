// A function that passes its pointer argument on, unmoved, to a (span T) argument of a callee is (span T) itself: the callee may
// read the rest of the object, which only the caller of the wrapper can check. Here the tail of the buffer is not initialized.
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
unsigned hash_bytes(const char *s, unsigned long n) {
  unsigned h = 0;
  for (unsigned long i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
  return h;
}
unsigned f(const char *s, unsigned long n) { return hash_bytes(s, n); }
int main() {
  char b[8];
  b[0] = 1;
  return (int)f(b, 8);
}
