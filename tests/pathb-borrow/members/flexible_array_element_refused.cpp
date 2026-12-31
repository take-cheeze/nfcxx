// An element of the flexible array lies outside the bytes the layout describes: a function that reads one has no summary,
// as before, and its caller is refused (never accepted with the element unchecked).
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
struct Str { unsigned long len; const char *owner; char c[]; };
char at(const Str *s, unsigned long i) { return s->c[i]; }
char first(const Str *s) { return s->c[0]; }
int main() {
  Str s;
  s.len = 0;
  s.owner = 0;
  return at(&s, 0) + first(&s);
}
