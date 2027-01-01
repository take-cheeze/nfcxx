// Through two wrappers, and one that calls itself.
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
unsigned hash_bytes(const char *s, unsigned long n) {
  unsigned h = 0;
  for (unsigned long i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
  return h;
}
unsigned f(const char *s, unsigned long n) { return hash_bytes(s, n); }
unsigned g(const char *s, unsigned long n) { return n == 0 ? 0 : f(s, n) + g(s, n - 1); }
int main() {
  char b[8];
  b[0] = 1;
  return (int)g(b, 8);
}
