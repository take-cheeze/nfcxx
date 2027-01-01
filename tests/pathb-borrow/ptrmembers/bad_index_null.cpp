// A null member: the method would index a pointer the checker knows nothing of.
// EXIT: 3
// DIAG: refused: reference member of unknown pointer provenance
// ALL: 3
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  Reader r{nullptr, 0, 0};
  return r.byte();
}
