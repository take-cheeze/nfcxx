// EXIT: 3
// DIAG: refused: position is not the container's own begin() or end()
// insert(pos, char) takes exactly this string's begin() or end(): another string's iterator, or one moved by an offset, is refused.
#include <string>
static int f() {
  std::string a(10, 'a'), b(100, 'b');
  a.insert(b.begin(), 'x');
  return (int)a.size();
}
int main() { return f(); }
