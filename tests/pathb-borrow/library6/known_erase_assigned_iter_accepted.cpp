// EXIT: 0
// KNOWN GAP (current behaviour, not a contract): an iterator that is assigned another iterator (`it = inner.begin()`) is a plain 8-byte
// copy, which drops the destination's provenance (the caveat of the third batch for istreambuf_iterator), so erasing it from another map
// is accepted although the node is gone. An iterator initialized in place (`auto it = m.find(k)`) keeps its loan.
#include <map>
static int f() {
  std::map<int, int> outer;
  outer[0] = 0;
  std::map<int, int>::iterator it = outer.begin();
  {
    std::map<int, int> inner;
    inner[1] = 1;
    it = inner.begin();
  }
  outer.erase(it);
  return 0;
}
int main() { return f(); }
