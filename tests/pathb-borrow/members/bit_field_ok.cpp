// A struct with bit-fields has a layout (its bit-fields are `(bits BIT WIDTH)` fields), so the functions that take one by reference
// have summaries, and a bit-field of a local is read and written: the constructor sets each ("Bit-fields" in
// docs/notes/pathb-borrowck.md). Before, every function here was refused (`no layout of (struct "Bits")`).
// EXIT: 0
// ALL: 0
struct Bits {
  int *p = nullptr;
  unsigned n = 0;
  unsigned cap : 31;
  unsigned inside : 1;
  Bits() : cap(0), inside(0) {}
};
unsigned room(const Bits &b) { return b.inside ? 0 : b.cap; }
void grow(Bits &b) { b.cap = b.cap * 2 + 1; }
void point(Bits &b, int *to) { b.p = to; }
int main() {
  int cell = 1;
  Bits b;
  grow(b);
  point(b, &cell);
  b.inside = 0;
  b.cap += 1;
  Bits c = b;
  return (int)room(c) - 2 + *b.p - 1;
}
