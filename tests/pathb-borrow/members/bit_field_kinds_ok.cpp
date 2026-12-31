// Bit-fields of other kinds: bool and enumeration ones, a signed one, ones that leave bits of their bytes unused, an unnamed one
// (padding, not listed), one that starts a new unit after a zero-width one, and ones beside an ordinary member in the bytes of
// one storage unit (`tag`: a store to `kind` reads and writes the unit's four bytes, of which only its own bits are its access).
// EXIT: 0
// ALL: 0
enum Color { Red, Green, Blue };
struct Flags {
  bool on : 1;
  Color color : 2;
  int delta : 5;
  unsigned : 3;
  unsigned wide : 12;
  unsigned : 0;
  unsigned next : 4;
};
struct Mixed {
  unsigned kind : 8;
  char tag;
  short count;
};
int weigh(const Flags &f) { return (f.on ? 1 : 0) + (int)f.color + f.delta + (int)f.wide + (int)f.next; }
void set(Mixed &m, unsigned k) { m.kind = k; }
int main() {
  Flags f;
  f.on = true;
  f.color = Blue;
  f.delta = -3;
  f.wide = 7;
  f.next = 2;
  Mixed m;
  m.tag = 'x';
  m.count = 0;
  m.kind = 1;
  set(m, 9);
  char *t = &m.tag;
  m.kind = m.kind + 1;
  *t = 'y';
  Flags g = f;
  return weigh(g) - 9 + (int)m.kind - 10 + (m.tag == 'y' ? 0 : 1) + m.count;
}
