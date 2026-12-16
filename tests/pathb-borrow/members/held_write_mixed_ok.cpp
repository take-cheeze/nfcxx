// A method that reads through a reference member and also writes its own field (a cursor's next()) gets a summary: the
// object is a write argument whose member is only read. Summary inference tries init first, which refuses at the first
// use of the unbound member, and moves on to write instead of giving up.
// EXIT: 0
// DIAG: (held 0 0 read)
// ALL: 3
#include <vector>
struct Cursor {
  const std::vector<int> &t;
  unsigned long p;
  int next() { int r = t[p]; p++; return r; }
};
struct Cell {
  const int &r;
  unsigned long p;
  int next() { int x = r + (int)p; p++; return x; }
};
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(4);
  Cursor c = {v, 0};
  int a = c.next();
  int five = 5;
  Cell k = {five, 0};
  return c.next() + a + k.next() == 12 ? 0 : 1;
}
