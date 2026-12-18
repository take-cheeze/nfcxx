// EXIT: 3
// DIAG: refused: position is not the container's own begin() or end()
#include <string>
static int f() {
  std::string a(10, 'a');
  a.insert(a.begin() + 90, 'x');
  return (int)a.size();
}
int main() { return f(); }
