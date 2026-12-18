// EXIT: 3
// DIAG: refused: unknown pointer provenance
// An iterator assigned from begin() has lost its provenance (assignment copies the bytes: the checker names no source for them), so reading a bit through
// it is refused, as a dereference of an unknown pointer is, rather than accepted unchecked.
#include <vector>
int main() {
  std::vector<bool>::const_iterator it;
  bool b;
  {
    const std::vector<bool> v(4, true);
    it = v.begin();
  }
  b = *it;
  return b;
}
