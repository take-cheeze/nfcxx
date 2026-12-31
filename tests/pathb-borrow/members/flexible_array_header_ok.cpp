// A struct that ends in a flexible array member has a layout of the members before it (the array has no byte in the object):
// functions that keep to the header have summaries ("Flexible array members" in docs/notes/pathb-borrowck.md). Before,
// (struct "Str") had no layout and each of them was refused.
// EXIT: 0
// ALL: 0
struct Str { unsigned long len; const char *owner; char c[]; };
unsigned long len(const Str *s) { return s->len; }
void setlen(Str *s, unsigned long n) { s->len = n; }
unsigned long &lenref(Str &s) { return s.len; }
int main() {
  Str s;
  s.owner = 0;
  s.len = 0;
  setlen(&s, 3);
  lenref(s) += 4;
  return (int)len(&s) - 7;
}
