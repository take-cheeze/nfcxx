// A union object behind a reference: a callee that writes one member, or reads it, has a summary, and so has its caller
// ("Union objects" in docs/notes/pathb-borrowck.md). Before, (union "Cell") had no layout and each of them was refused.
// EXIT: 0
// ALL: 0
union Cell { long n; double d; };
void put(Cell &c, long v) { c.n = v; }
long get(const Cell &c) { return c.n; }
long &pick(Cell &c) { return c.n; }
int main() {
  Cell c;
  put(c, 3);
  pick(c) += 4;
  return (int)get(c) - 7;
}
