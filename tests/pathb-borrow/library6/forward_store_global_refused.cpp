// EXIT: 3
// DIAG: refused: 
// The alias std::forward returns is the argument's own address, so storing it where it outlives the local is refused.
#include <utility>
static int *g;
static void keep(int &&r) { g = &r; }
static int f() {
  int x = 1;
  keep(std::forward<int>(x));
  return x;
}
int main() { return f(); }
