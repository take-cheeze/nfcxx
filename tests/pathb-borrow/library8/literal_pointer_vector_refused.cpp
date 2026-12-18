// EXIT: 3
// DIAG: refused: a character array argument must be a string literal
// emplace_back of a local array into a vector of pointers would keep the array's address.
#include <vector>
static int f() {
  std::vector<const char *> v;
  char buf[4] = {'a', 'b', 'c', 0};
  v.emplace_back(buf);
  return (int)v.size();
}
int main() { return f(); }
