// The bytes of a union argument, passed on with a count: the caller may have an array of U there, as for a struct
// (span_forward_struct_refused.cpp), so the wrapper has no summary. `b[1..3]` are not initialized here.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
unsigned hash_bytes(const char *s, unsigned long n) {
  unsigned h = 0;
  for (unsigned long i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
  return h;
}
union U { char c; int i; };
unsigned hash(const U *u, unsigned long n) { return hash_bytes((const char *)u, n * sizeof(U)); }
int main() {
  U b[4];
  b[0].i = 1;
  return (int)hash(b, 4);
}
