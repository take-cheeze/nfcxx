// A struct with an __int128 member has a layout: the member is (array 16 unsigned_char), the 16-byte object the IR holds it as
// ("Sixteen-byte scalar members" in docs/notes/pathb-borrowck.md). Functions that take the struct by reference have summaries.
// Before, (struct "Slot") had no layout and each of them was refused.
// EXIT: 0
// ALL: 0
struct Slot { long tag; __int128 off; int *p; };
void put(Slot &s, __int128 v) { s.off = v; }
__int128 get(const Slot &s) { return s.off; }
__int128 &pick(Slot &s) { return s.off; }
void bump(Slot &s, __int128 v) { s.off += v; }   // read and written: a write argument (see copy_update_ok.cpp)
int main() {
  int x = 0;
  Slot s;
  s.tag = 1;
  s.p = &x;
  s.off = 0;
  put(s, 3);
  pick(s) += 4;
  bump(s, 2);
  return (int)get(s) - 9 + x;
}
